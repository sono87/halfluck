/*
 * VI: the N64 retrace event comes from the Wii VI post-retrace interrupt.
 * Framebuffer swaps are tracked only for the scheduler's bookkeeping; the
 * picture itself is produced by the GX renderer (EFB -> XFB copy).
 */
#include <ogc/video.h>
#include "shim.h"

OSViMode osViModeTable[56];

static OSMesgQueue *vi_mq;
static OSMesg vi_msg;
static u32 vi_fields = 1, vi_counter;
static void *vi_cur_fb, *vi_next_fb;
static volatile u32 vi_retraces;
static int vi_black;

static void vi_retrace(u32 cnt)
{
    vi_retraces++;
    vi_cur_fb = vi_next_fb;
    if (vi_mq && ++vi_counter >= vi_fields) {
        vi_counter = 0;
        osSendMesg(vi_mq, vi_msg, OS_MESG_NOBLOCK);
    }
}

/* watchdog aid: report the retrace queue and wake a waiter that should be running */
void shim_vi_dump(void (*out)(const char *fmt, ...))
{
    u32 lvl = IRQ_Disable();
    if (vi_mq) {
        out("  vi: retraces %u fields %u queue %d/%d waiter %d\n", (unsigned)vi_retraces, (unsigned)vi_fields,
            (int)vi_mq->validCount, (int)vi_mq->msgCount, vi_mq->mtqueue ? (int)vi_mq->mtqueue->id : -1);
        if (vi_mq->validCount && vi_mq->mtqueue) {
            out("  vi: waiter stuck with messages queued, waking it\n");
            shim_wake_one(&vi_mq->mtqueue);
        }
    }
    IRQ_Restore(lvl);
}

void osCreateViManager(OSPri pri)
{
    VIDEO_SetPostRetraceCallback(vi_retrace);
}

void osViSetEvent(OSMesgQueue *mq, OSMesg msg, u32 retraceCount)
{
    u32 lvl = IRQ_Disable();
    vi_mq = mq;
    vi_msg = msg;
    vi_fields = retraceCount ? retraceCount : 1;
    vi_counter = 0;
    IRQ_Restore(lvl);
}

void (*shim_vi_swap_hook)(u32 phys);
void osViSwapBuffer(void *fb)
{
    vi_next_fb = fb;
    if (shim_vi_swap_hook) shim_vi_swap_hook((u32)fb & 0x00FFFFFF);
}
void *osViGetCurrentFramebuffer(void) { return vi_cur_fb; }
void *osViGetNextFramebuffer(void) { return vi_next_fb; }
void osViBlack(u8 active) { vi_black = active; }
void osViSetMode(OSViMode *mode) { (void)mode; }
void osViSetXScale(f32 s) { (void)s; }
void osViSetYScale(f32 s) { (void)s; }
void osViSetSpecialFeatures(u32 f) { (void)f; }
void osViRepeatLine(u8 active) { (void)active; }
void osViFade(u8 active, u16 factor) { (void)active; (void)factor; }
u32 osViGetStatus(void) { return 0; }
u32 osViGetCurrentMode(void) { return 0; }
u32 osViGetCurrentLine(void) { return 0; }
u32 osViGetCurrentField(void) { return vi_retraces & 1; }

u32 shim_vi_retrace_count(void) { return vi_retraces; }
int shim_vi_is_black(void) { return vi_black; }
