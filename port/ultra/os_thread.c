/*
 * Threads: OSThread -> LWP. Both kernels are strictly priority-preemptive
 * without timeslicing, so N64 priorities map in order (pri/2, all game
 * priorities 0/10/20/30/40/250 stay distinct).
 */
#include <malloc.h>
#include "shim.h"

#define THREAD_STACK_SIZE (128 * 1024)
#define HOST_THREADS 4

static OSThread *thread_list;
static OSThread host_threads[HOST_THREADS];

static u8 map_pri(OSPri p)
{
    int l = p / 2;
    if (l < 1) l = 1;
    if (l > LWP_PRIO_HIGHEST) l = LWP_PRIO_HIGHEST;
    return (u8)l;
}

static void shim_init_thread(OSThread *t, OSId id, OSPri pri)
{
    ShimThread *s = shim_st(t);
    memset(t, 0, sizeof(*t));
    t->id = id;
    t->priority = pri;
    t->state = OS_STATE_STOPPED;
    s->magic = SHIM_THREAD_MAGIC;
    s->handle = LWP_THREAD_NULL;
    LWP_InitQueue(&s->waitq);
}

OSThread *shim_self(void)
{
    lwp_t me = LWP_GetSelf();
    OSThread *t;
    u32 lvl;
    int i;

    for (t = thread_list; t; t = t->tlnext)
        if (shim_st(t)->handle == me) return t;

    /* a host (non-game) thread talking to libultra: give it a shadow OSThread */
    lvl = IRQ_Disable();
    for (i = 0; i < HOST_THREADS; i++) {
        OSThread *h = &host_threads[i];
        if (shim_st(h)->magic != SHIM_THREAD_MAGIC) {
            shim_init_thread(h, 1000 + i, OS_PRIORITY_MAX);
            shim_st(h)->handle = me;
            h->state = OS_STATE_RUNNING;
            h->tlnext = thread_list;
            thread_list = h;
            IRQ_Restore(lvl);
            return h;
        }
    }
    IRQ_Restore(lvl);
    shim_log("shim: out of host thread slots\n");
    return NULL;
}

void *host_kthread_self(void);
void host_kthread_regs(void *k, unsigned *pc, unsigned *lr, unsigned *sp);

static void *thread_tramp(void *arg)
{
    OSThread *t = arg;
    ShimThread *s = shim_st(t);
    s->handle = LWP_GetSelf(); /* may run before LWP_CreateThread returns */
    s->kthr = host_kthread_self();
    t->state = OS_STATE_RUNNING;
    s->entry(s->arg);
    t->state = OS_STATE_STOPPED;
    return NULL;
}

void osCreateThread(OSThread *t, OSId id, void (*entry)(void *), void *arg, void *sp, OSPri pri)
{
    u32 lvl;
    (void)sp; /* the N64 stack is far too small for native code; we allocate our own */
    shim_init_thread(t, id, pri);
    shim_st(t)->entry = entry;
    shim_st(t)->arg = arg;
    lvl = IRQ_Disable();
    t->tlnext = thread_list;
    thread_list = t;
    IRQ_Restore(lvl);
}

void osStartThread(OSThread *t)
{
    ShimThread *s = shim_st(t);
    if (s->handle == LWP_THREAD_NULL) {
        lwp_t h;
        if (!s->stack) s->stack = memalign(32, THREAD_STACK_SIZE);
        if ((u32)s->stack + THREAD_STACK_SIZE > N64_WINDOW_END)
            shim_log("shim: thread %d stack %p outside N64 window\n", (int)t->id, s->stack);
        t->state = OS_STATE_RUNNABLE;
        if (LWP_CreateThread(&h, thread_tramp, t, s->stack, THREAD_STACK_SIZE,
                             map_pri(t->priority)) < 0) {
            shim_log("shim: LWP_CreateThread failed for thread %d\n", (int)t->id);
            return;
        }
        if (s->handle == LWP_THREAD_NULL) s->handle = h;
    } else if (t->state == OS_STATE_STOPPED) {
        t->state = OS_STATE_RUNNABLE;
        LWP_ResumeThread(s->handle);
    }
}

void osStopThread(OSThread *t)
{
    if (!t) t = shim_self();
    if (!t) return;
    t->state = OS_STATE_STOPPED;
    LWP_SuspendThread(shim_st(t)->handle);
}

void osDestroyThread(OSThread *t)
{
    osStopThread(t);
}

void osYieldThread(void)
{
    LWP_YieldThread();
}

void osSetThreadPri(OSThread *t, OSPri pri)
{
    if (!t) t = shim_self();
    if (!t) return;
    t->priority = pri;
    if (shim_st(t)->handle != LWP_THREAD_NULL)
        LWP_SetThreadPriority(shim_st(t)->handle, map_pri(pri));
}

OSPri osGetThreadPri(OSThread *t)
{
    if (!t) t = shim_self();
    return t ? t->priority : 0;
}

OSId osGetThreadId(OSThread *t)
{
    if (!t) t = shim_self();
    return t ? t->id : 0;
}

/* Interrupt mask: the Wii has one global enable (MSR[EE]); any mask that is
 * not OS_IM_NONE means "interrupts on". */
OSIntMask osSetIntMask(OSIntMask im)
{
    u32 msr, old;
    __asm__ volatile("mfmsr %0" : "=r"(msr));
    old = (msr & 0x8000) ? OS_IM_ALL : OS_IM_NONE;
    if (im == OS_IM_NONE) msr &= ~0x8000u;
    else msr |= 0x8000u;
    __asm__ volatile("mtmsr %0" : : "r"(msr));
    return old;
}

OSIntMask osGetIntMask(void)
{
    u32 msr;
    __asm__ volatile("mfmsr %0" : "=r"(msr));
    return (msr & 0x8000) ? OS_IM_ALL : OS_IM_NONE;
}

/* Debug: one line per game thread (id, N64 priority, state). */
void shim_dump_threads(void (*out)(const char *fmt, ...))
{
    OSThread *t;
    for (t = thread_list; t; t = t->tlnext) {
        unsigned pc = 0, lr = 0, sp = 0, i;
        if (shim_st(t)->kthr) host_kthread_regs(shim_st(t)->kthr, &pc, &lr, &sp);
        out("  thread %d pri %d state %d%s pc %08x lr %08x bt", (int)t->id, (int)t->priority, (int)t->state,
            LWP_ThreadIsSuspended(shim_st(t)->handle) ? " (suspended)" : "", pc, lr);
        for (i = 0; i < 8 && sp >= 0x80000000u && sp < 0x81800000u && !(sp & 3); i++) {
            out(" %08x", ((unsigned *)sp)[1]);
            sp = ((unsigned *)sp)[0];
        }
        out("\n");
    }
}
