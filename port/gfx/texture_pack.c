#include <gccore.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "log.h"
#include "texture_pack.h"
#include "wii_mem.h"

enum { TEXTURE_COUNT = 2698, HEADER = 16, RECORD = 16, MAX_PACK = 16 * 1024 * 1024 };
static WiiTexture textures[TEXTURE_COUNT];
static u8 used[TEXTURE_COUNT];
static u8 missing[TEXTURE_COUNT];
static unsigned loaded;
static volatile int hd_requested = 1;
static int hd_render_task = 1;
int wii_hd_assets_enabled = 1;

void wii_graphics_request_toggle(void)
{
    hd_requested = !hd_requested;
}

int wii_graphics_begin_frame(void)
{
    wii_hd_assets_enabled = hd_requested;
    return wii_hd_assets_enabled;
}

void texture_pack_set_render_mode(int hd)
{
    hd_render_task = hd;
}
static int current_stage = -1;
extern int bossGetStageNum(void);

static u16 read16(const u8 *p) { return ((u16)p[0] << 8) | p[1]; }
static u32 read32(const u8 *p) { return ((u32)read16(p) << 16) | read16(p + 2); }

void texture_pack_open(const char *path)
{
    FILE *f = fopen(path, "rb");
    u8 header[HEADER], *table = NULL, *pixels;
    long size;
    u32 count, begin, next, i;
    unsigned previous = 0;
    if (!f) {
        log_printf("textures: using original assets\n");
        return;
    }
    if (fseek(f, 0, SEEK_END) || (size = ftell(f)) < HEADER || size > MAX_PACK ||
        fseek(f, 0, SEEK_SET) || fread(header, 1, HEADER, f) != HEADER ||
        memcmp(header, "GWTX", 4) || read32(header + 4) != 1 ||
        read32(header + 12) != (u32)size) goto invalid;
    count = read32(header + 8);
    if (!count || count > TEXTURE_COUNT) goto invalid;
    begin = (HEADER + count * RECORD + 31) & ~31u;
    if (begin >= (u32)size) goto invalid;
    table = malloc(count * RECORD);
    if (!table || fread(table, RECORD, count, f) != count) goto invalid;
    next = begin;
    for (i = 0; i < count; ++i) {
        const u8 *r = table + i * RECORD;
        u32 id = read16(r), lw = read16(r+2), lh = read16(r+4);
        u32 w = read16(r+6), h = read16(r+8), fmt = read16(r+10);
        u32 block = fmt == GX_TF_CMPR ? 8 : 4;
        if (id >= TEXTURE_COUNT || (i && id <= previous) ||
            !lw || lw > 256 || !lh || lh > 256 ||
            !w || w > 256 || (w & (w-1)) || !h || h > 256 || (h & (h-1)) ||
            (fmt != GX_TF_RGB565 && fmt != GX_TF_RGBA8 && fmt != GX_TF_CMPR) ||
            read32(r+12) != next) goto invalid;
        previous = id;
        next += ((w+block-1)/block) * ((h+block-1)/block) * (fmt == GX_TF_RGBA8 ? 64 : 32);
        if (next > (u32)size) goto invalid;
    }
    if (next != (u32)size || fseek(f, begin, SEEK_SET)) goto invalid;
    pixels = mem2_reserve(size - begin);
    if (!pixels || fread(pixels, 1, size - begin, f) != (u32)size - begin) goto invalid;
    DCFlushRange(pixels, size - begin);
    for (i = 0; i < count; ++i) {
        const u8 *r = table + i * RECORD;
        WiiTexture *t = &textures[read16(r)];
        *t = (WiiTexture){pixels + (read32(r+12) - begin), read16(r+2), read16(r+4),
                          read16(r+6), read16(r+8), read16(r+10)};
    }
    loaded = count;
    log_printf("textures: %u replacements loaded (%lu bytes)\n", loaded, size - begin);
    free(table);
    fclose(f);
    return;

invalid:
    log_printf("textures: invalid or unreadable pack; using original assets\n");
    free(table);
    fclose(f);
}

/* Zero means unmarked. Valid results are the cartridge ID plus one. */
unsigned texture_pack_id(const u8 *source)
{
    u32 address = (u32)source;
    unsigned id;
    if (address < 0x80000008 || address >= 0x81000000 || (address & 7)) return 0;
    id = ((u32)source[-8] << 8) | source[-7];
    if (id >= TEXTURE_COUNT) return 0;
    if (*(const u32 *)(source - 4) != (0x47455458u ^ address ^ id)) return 0;
    return id + 1;
}

const WiiTexture *texture_pack_find(unsigned id, u32 width, u32 height)
{
    const WiiTexture *t;
    if (!hd_render_task || !id || id > TEXTURE_COUNT) return NULL;
    t = &textures[id-1];
    if (!t->pixels) return NULL;
    if (t->logical_w == width && t->logical_h == height) return t;
    /* The cartridge packs its half-resolution mip in the same tagged
     * allocation. The binder normalizes coordinates by the active tile. */
    if (t->logical_w == 2 * width && t->logical_h == 2 * height) return t;
    return NULL;
}

void texture_pack_used(unsigned id)
{
    int stage = bossGetStageNum();
    if (stage != current_stage) {
        memset(used, 0, sizeof(used));
        current_stage = stage;
    }
    if (!used[id-1]) {
        used[id-1] = 1;
        log_printf("textures: stage %d GX replacement %04x bound\n", stage, id-1);
    }
}

void texture_pack_missing(unsigned id, u32 width, u32 height)
{
    if (!hd_render_task) return;
    static int stage_seen = -1;
    int stage = bossGetStageNum();
    if (stage != stage_seen) {
        memset(missing, 0, sizeof(missing));
        stage_seen = stage;
    }
    if (!missing[id-1]) {
        missing[id-1] = 1;
        log_printf("HD missing: stage %d texture %04x %ux%u\n",
                   stage, id-1, (unsigned)width, (unsigned)height);
    }
}
