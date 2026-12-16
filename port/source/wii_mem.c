/*
 * Memory layout (Hollywood/Broadway):
 *   MEM1 24 MB 1T-SRAM  : code, hot game state, GX FIFO, framebuffers (lowest latency)
 *   MEM2 64 MB GDDR3    : ROM image, level/asset data, audio (bulk)
 * Large static blocks are carved from the bottom of the MEM2 arena before
 * newlib's heap can grow into it, so their placement is deterministic.
 */
#include <gccore.h>
#include <ogc/irq.h>
#include "wii_mem.h"

void *mem2_reserve(u32 size)
{
    u32 level, lo, hi;
    level = IRQ_Disable();
    lo = ((u32)SYS_GetArena2Lo() + 31) & ~31u;
    hi = (u32)SYS_GetArena2Hi();
    size = (size + 31) & ~31u;
    if (lo + size > hi) {
        IRQ_Restore(level);
        return NULL;
    }
    SYS_SetArena2Lo((void *)(lo + size));
    IRQ_Restore(level);
    return (void *)lo;
}

u32 mem1_free(void) { return (u32)SYS_GetArena1Hi() - (u32)SYS_GetArena1Lo(); }
u32 mem2_free(void) { return (u32)SYS_GetArena2Hi() - (u32)SYS_GetArena2Lo(); }
