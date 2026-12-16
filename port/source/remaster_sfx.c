#include "remaster_sfx.h"

#include <gccore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_EFFECTS 262
#define MAX_BANK_BYTES (4 * 1024 * 1024)
#define BLOCK_BYTES 128
#define BLOCK_SAMPLES 249
#define BLOCK_CACHE 8

static WiiSfxEntry entries[MAX_EFFECTS];
static unsigned entry_count;
static u8 *encoded;
static u8 reported[MAX_EFFECTS];
extern void log_printf(const char *fmt, ...);

void wii_sfx_open(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return;
    u32 header[3];
    if (fread(header, sizeof(u32), 3, file) != 3 || header[0] != 0x47455331 ||
        !header[1] || header[1] > MAX_EFFECTS || !header[2] || header[2] > MAX_BANK_BYTES)
        goto failed;
    unsigned count = header[1];
    if (fread(entries, sizeof(*entries), count, file) != count)
        goto failed;
    unsigned logical = 0, packed = 0, previous_id = 0;
    for (unsigned i = 0; i < count; i++) {
        const WiiSfxEntry *entry = &entries[i];
        if (entry->id <= previous_id || entry->id >= MAX_EFFECTS || !entry->samples ||
            entry->samples > 22050u * 60 || entry->start != logical || entry->packed != packed ||
            entry->loop_end > entry->samples ||
            (entry->loop_end && entry->loop_start >= entry->loop_end))
            goto failed;
        logical += (entry->samples * 2 + 31) & ~31u;
        packed += ((entry->samples + BLOCK_SAMPLES-1) / BLOCK_SAMPLES) * BLOCK_BYTES;
        previous_id = entry->id;
    }
    if (logical >= 0x01000000u || packed != header[2])
        goto failed;
    /* A low MEM1 heap allocation here could move the game's later N64
     * segment-0 allocations past their 24-bit address limit. Audio commands
     * refer to this bank by tag, so it can live entirely above that window. */
    void *arena_top = SYS_GetArena1Hi();
    u32 start = ((u32)arena_top - packed) & ~31u;
    if (start < 0x81000000u || start < (u32)SYS_GetArena1Lo())
        goto failed;
    encoded = (u8 *)start;
    SYS_SetArena1Hi(encoded);
    if (fread(encoded, 1, packed, file) != packed) {
        SYS_SetArena1Hi(arena_top);
        goto failed;
    }
    fclose(file);
    entry_count = count;
    log_printf("HD SFX: %u cues loaded, %u compressed bytes\n", count, packed);
    return;

failed:
    fclose(file);
    encoded = NULL;
    log_printf("HD SFX: bank unavailable\n");
}

const WiiSfxEntry *wii_sfx_entries(unsigned *count)
{
    *count = entry_count;
    return entries;
}

static int clamp(int value, int lo, int hi)
{
    return value < lo ? lo : value > hi ? hi : value;
}

static const s16 *decoded_block(unsigned offset)
{
    static const s16 steps[] = {
        7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,
        80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,
        449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,
        1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,
        7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,
        22385,24623,27086,29794,32767
    };
    static const s8 adjustments[] = {-1,-1,-1,-1,2,4,6,8};
    static struct {
        unsigned key;
        s16 pcm[BLOCK_SAMPLES];
    } cache[BLOCK_CACHE];
    static unsigned cursor;
    for (unsigned i = 0; i < BLOCK_CACHE; i++)
        if (cache[i].key == offset + 1)
            return cache[i].pcm;

    unsigned slot = cursor++ % BLOCK_CACHE;
    const u8 *src = encoded + offset;
    s16 *out = cache[slot].pcm;
    int predictor = (s16)(src[0] | src[1] << 8);
    int index = clamp(src[2], 0, 88);
    out[0] = predictor;
    for (unsigned i = 0; i < BLOCK_SAMPLES - 1; i++) {
        unsigned code = (src[4 + i/2] >> ((i % 2)*4)) & 15;
        int step = steps[index];
        int delta = ((2*(code & 7) + 1) * step) >> 3;
        predictor = clamp(predictor + (code & 8 ? -delta : delta), -32768, 32767);
        out[i+1] = predictor;
        index = clamp(index + adjustments[code & 7], 0, 88);
    }
    cache[slot].key = offset + 1;
    return out;
}

int wii_sfx_read(unsigned address, void *dest, unsigned bytes)
{
    if ((address & WII_SFX_ADDRESS_MASK) != WII_SFX_ADDRESS)
        return 0;
    unsigned offset = address & ~WII_SFX_ADDRESS_MASK;
    unsigned lo = 0, hi = entry_count;
    while (lo < hi) {
        unsigned middle = (lo + hi) / 2;
        if (entries[middle].start <= offset)
            lo = middle + 1;
        else
            hi = middle;
    }
    memset(dest, 0, bytes);
    if (!lo)
        return 1;
    const WiiSfxEntry *entry = &entries[lo-1];
    unsigned sample = (offset-entry->start)/2;
    if (sample >= entry->samples)
        return 1;
    if (!reported[entry->id]) {
        reported[entry->id] = 1;
        log_printf("HD SFX: cue %u played\n", entry->id);
    }
    unsigned remain = bytes/2;
    if (remain > entry->samples - sample)
        remain = entry->samples - sample;
    s16 *out = dest;
    while (remain) {
        unsigned in_block = sample % BLOCK_SAMPLES;
        unsigned take = BLOCK_SAMPLES - in_block;
        if (take > remain)
            take = remain;
        const s16 *block = decoded_block(entry->packed + sample / BLOCK_SAMPLES * BLOCK_BYTES);
        memcpy(out, block + in_block, take * sizeof(*out));
        remain -= take;
        sample += take;
        out += take;
    }
    return 1;
}
