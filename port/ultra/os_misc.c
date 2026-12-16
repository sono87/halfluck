/* Remaining libultra OS services: globals, caches, TLB, RCP tasks, AI, debug. */
#include <stdarg.h>
#include <stdio.h>
#include "shim.h"
#include "../source/log.h"

u32 osTvType = TV_TYPE_NTSC;
s32 osRomType = 0;
u32 osResetType = 0;
s32 osCicId = 6102;
s32 osVersion = 1;
u32 osMemSize = 0x400000;
u32 osRomBase = 0xB0000000;
u8 osAppNMIBuffer[64];
u64 osClockRate = OS_CPU_COUNTER; /* osInitialize applies the 3/4 on the N64: 46.875 MHz */

void (*shim_gfx_task_hook)(OSTask *t);
void (*shim_audio_task_hook)(OSTask *t);

static u32 phys_outside_window;

void shim_log(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    log_printf("%s", buf);
}

void osInitialize(void) {}
u32 osGetMemSize(void) { return osMemSize; }

/* ---------------------------------------------------------------- memory */

u32 osVirtualToPhysical(void *addr)
{
    u32 a = (u32)addr;
    if (a >= N64_WINDOW_END && a < 0xC0000000u && phys_outside_window++ < 8)
        shim_log("shim: osVirtualToPhysical(%p) outside the N64 window\n", addr);
    return a & 0x1FFFFFFFu;
}

void *osPhysicalToVirtual(u32 addr) { return (void *)(addr | 0x80000000u); }

/* The RCP is replaced by CPU-side translation, and GX consumers flush what
 * they hand to the GPU themselves, so N64 cache maintenance is a no-op. */
void osWritebackDCache(void *p, s32 n) {}
void osWritebackDCacheAll(void) {}
void osInvalDCache(void *p, s32 n) {}
void osInvalICache(void *p, s32 n) {}

/* Native code is linked at its final address: no TLB mapping needed. */
void osMapTLB(s32 index, OSPageMask pm, void *vaddr, u32 even, u32 odd, s32 asid) {}
void osMapTLBRdb(void) {}
void osUnmapTLB(s32 index) {}
void osUnmapTLBAll(void) {}
void osSetTLBASID(s32 asid) {}

/* ---------------------------------------------------------- RCP (SP/DP) */

static OSTask *sp_loaded;

void osSpTaskLoad(OSTask *t) { sp_loaded = t; }

void osSpTaskStartGo(OSTask *t)
{
    if (t->t.type == M_GFXTASK) {
        if (shim_gfx_task_hook) shim_gfx_task_hook(t);
        shim_post_event(OS_EVENT_SP);
        shim_post_event(OS_EVENT_DP);
    } else {
        if (t->t.type == M_AUDTASK) {
            extern void n64audio_run(const u32 *list, u32 bytes);
            n64audio_run((const u32 *)t->t.data_ptr, t->t.data_size);
            if (shim_audio_task_hook) shim_audio_task_hook(t);
        }
        shim_post_event(OS_EVENT_SP);
    }
}

void osSpTaskYield(void) {}
OSYieldResult osSpTaskYielded(OSTask *t) { return 0; }
void osDpGetCounters(u32 *c) { c[0] = c[1] = c[2] = c[3] = 0; }
u32 osDpGetStatus(void) { return 0; }
void osDpSetStatus(u32 s) {}
u32 osSpGetStatus(void) { return 0; }
void osSpSetStatus(u32 s) {}

/* ------------------------------------------------------------ AI (phase 4) */

/* AI: see os_ai.c */

/* ----------------------------------------------------------------- debug */

void osSyncPrintf(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    log_printf("%s", buf);
}

void osWriteHost(void *buf, u32 n) {}
void osReadHost(void *buf, u32 n) {}
void osLogEvent(void *log, s16 code, s16 numArgs, ...) {}
