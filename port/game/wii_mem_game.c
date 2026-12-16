/*
 * Game memory on the Wii: replaces src/tlb_manage.c.
 *
 * On the N64 the game's memory pool runs from _bssSegmentEnd up to a block
 * that the TLB manager uses to page game code in from ROM on demand. Native
 * code is fully resident in the DOL, so no paging happens here: the pool is
 * a fixed block in MEM1 bss (fast 1T-SRAM, inside the 16 MB N64 window).
 */
#include <ultra64.h>
#include "tlb_manage.h"

/* the N64 pool was ~3.1 MB (4 MB console minus code, data and stacks) */
#define GAME_POOL_SIZE (4 * 1024 * 1024)

/* the game takes &_bssSegmentEnd as the start of its pool */
u8 _bssSegmentEnd[GAME_POOL_SIZE] __attribute__((aligned(64)));

u32 g_tlbmanageMappingTableEnd;
u8 (*g_tlbmanageTlbAllocatedBlock)[TLB_BLOCK_SIZE] =
    (u8 (*)[TLB_BLOCK_SIZE])(_bssSegmentEnd + GAME_POOL_SIZE);

void tlbmanageEstablishManagementTable(void) {}
void tlbmanageResetCurrentEntriesCount(void) {}
s32 tlbmanageGetIndexForEntry(int entry) { return -1; }
void tlbmanageRemoveEntry(u32 entry) {}
void tlbmanageRemoveEntryByIndex(s32 index) {}
void tlbmanageTranslateLoadRomFromTlbAddress(u32 address) {}
u8 (*tlbmanageGetTlbAllocatedBlock(void))[TLB_BLOCK_SIZE] { return g_tlbmanageTlbAllocatedBlock; }

/* ------------------------------------------------ other N64-only symbols */

/* crash.c walks libultra's run queue to resume a faulted thread (TLB miss) */
OSThread *__osRunQueue;
OSThread *__osGetCurrFaultedThread(void) { return NULL; }
void __osEnqueueThread(OSThread **q, OSThread *t) {}

/* remote debugger token: none on retail hardware */
s32 rmonGetToken(void) { return 0; }

s32 osDpSetNextBuffer(void *buf, u64 size) { return 0; }

/* RSP microcode images: the tasks are executed by the GX renderer instead,
 * these only give OSTask fields valid addresses. */
u64 rspbootTextStart[2], rspbootTextEnd[1];
u64 gsp3DTextStart[2], gsp3DDataStart[2];
u64 aspMainTextStart[2], aspMainDataStart[2];
