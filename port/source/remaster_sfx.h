#ifndef WII_REMASTER_SFX_H
#define WII_REMASTER_SFX_H

#define WII_SFX_ADDRESS 0xF0000000u
#define WII_SFX_ADDRESS_MASK 0xFF000000u

typedef struct {
    unsigned id, start, samples, loop_start, loop_end, packed;
} WiiSfxEntry;

void wii_sfx_open(const char *path);
const WiiSfxEntry *wii_sfx_entries(unsigned *count);
int wii_sfx_read(unsigned address, void *target, unsigned bytes);

#endif
