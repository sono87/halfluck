/*
 * libultra -> libogc shim: shared internals.
 *
 * Address model: N64 "physical" addresses are Wii physical addresses.
 * Everything the game addresses (code, data, heap, stacks) lives in MEM1
 * below 16 MB (0x80000000-0x80FFFFFF), so osVirtualToPhysical yields
 * 0x00xxxxxx exactly like on the N64 and display-list segment 0 needs no
 * translation. MEM1 is also the low-latency 1T-SRAM.
 */
#ifndef GE_SHIM_H
#define GE_SHIM_H

/* PR/os.h declares bcopy/bcmp/bzero with int sizes; keep them away from newlib's */
#define bcopy n64_bcopy
#define bcmp  n64_bcmp
#define bzero n64_bzero
#include <ultra64.h>
#undef bcopy
#undef bcmp
#undef bzero

#include <string.h>
#include <ogc/lwp.h>
#include <ogc/irq.h>
#include <ogc/cache.h>
#include <ogc/system.h>

/* Wii time base (60.75 MHz). lwp_watchdog.h would drag in GX/GU headers whose
 * Mtx/Vtx/gu* names collide with libultra's, so read the TB directly. */
static inline u64 gettime(void)
{
    u32 hi, lo, hi2;
    do {
        __asm__ volatile("mftbu %0" : "=r"(hi));
        __asm__ volatile("mftb %0" : "=r"(lo));
        __asm__ volatile("mftbu %0" : "=r"(hi2));
    } while (hi != hi2);
    return ((u64)hi << 32) | lo;
}

#define N64_WINDOW_END 0x81000000u /* end of the game-addressable MEM1 window */

/* per-thread host state, kept inside OSThread.context (unused on the Wii) */
typedef struct {
    u32 magic;
    lwp_t handle;
    lwpq_t waitq;
    void (*entry)(void *);
    void *arg;
    void *stack;
    void *kthr; /* kernel thread, for the watchdog's sampler */
} ShimThread;

#define SHIM_THREAD_MAGIC 0x47453037u /* 'GE07' */

static inline ShimThread *shim_st(OSThread *t) { return (ShimThread *)&t->context; }

OSThread *shim_self(void);
void shim_block_on(OSThread **q);   /* IRQs must be disabled */
void shim_wake_one(OSThread **q);   /* IRQs must be disabled */
void shim_post_event(OSEvent e);    /* IRQ-safe */

/* hooks the port installs: what an RSP task "is" on the Wii */
extern void (*shim_gfx_task_hook)(OSTask *t);   /* phase 3: GX renderer */
extern void (*shim_audio_task_hook)(OSTask *t); /* phase 4: audio */

/* host setup */
void shim_set_rom(const u8 *rom, u32 size);
void shim_set_eeprom_path(const char *path);
void shim_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* N64 count register: 46.875 MHz; Wii time base: 60.75 MHz (ratio 125/162) */
static inline u64 shim_tb_to_count(u64 tb) { return tb / 162 * 125 + (tb % 162) * 125 / 162; }
static inline u64 shim_count_to_ns(u64 c) { return c * 64 / 3; }

#endif
