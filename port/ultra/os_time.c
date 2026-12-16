/* Count register, OSTime and OSTimer on top of the Wii time base and alarms. */
#include <time.h>
#include "shim.h"

#define MAX_TIMERS 16

static s64 time_offset; /* osSetTime */
static struct {
    OSTimer *t;
    syswd_t alarm;
} timers[MAX_TIMERS];

u32 osGetCount(void)
{
    return (u32)shim_tb_to_count(gettime());
}

OSTime osGetTime(void)
{
    return (OSTime)((s64)shim_tb_to_count(gettime()) + time_offset);
}

void osSetTime(OSTime t)
{
    time_offset = (s64)t - (s64)shim_tb_to_count(gettime());
}

static void count_to_ts(u64 c, struct timespec *ts)
{
    u64 ns = shim_count_to_ns(c);
    if (ns == 0) ns = 1;
    ts->tv_sec = ns / 1000000000ull;
    ts->tv_nsec = ns % 1000000000ull;
}

static void timer_fire(syswd_t alarm, void *arg)
{
    OSTimer *t = arg;
    if (t->mq) osSendMesg(t->mq, t->msg, OS_MESG_NOBLOCK);
}

static int timer_slot(OSTimer *t, int create)
{
    int i, free_slot = -1;
    for (i = 0; i < MAX_TIMERS; i++) {
        if (timers[i].t == t) return i;
        if (!timers[i].t && free_slot < 0) free_slot = i;
    }
    if (!create || free_slot < 0) return -1;
    if (timers[free_slot].alarm == 0 || timers[free_slot].alarm == SYS_WD_NULL) {
        if (SYS_CreateAlarm(&timers[free_slot].alarm) < 0) return -1;
    }
    timers[free_slot].t = t;
    return free_slot;
}

int osSetTimer(OSTimer *t, OSTime countdown, OSTime interval, OSMesgQueue *mq, OSMesg msg)
{
    struct timespec start, period;
    u32 lvl = IRQ_Disable();
    int i = timer_slot(t, 1);
    IRQ_Restore(lvl);
    if (i < 0) {
        shim_log("shim: out of timers\n");
        return -1;
    }
    t->interval = interval;
    t->value = countdown ? countdown : interval;
    t->mq = mq;
    t->msg = msg;
    count_to_ts(t->value, &start);
    if (interval) {
        count_to_ts(interval, &period);
        SYS_SetPeriodicAlarm(timers[i].alarm, &start, &period, timer_fire, t);
    } else {
        SYS_SetAlarm(timers[i].alarm, &start, timer_fire, t);
    }
    return 0;
}

int osStopTimer(OSTimer *t)
{
    u32 lvl = IRQ_Disable();
    int i = timer_slot(t, 0);
    if (i < 0) {
        IRQ_Restore(lvl);
        return -1;
    }
    SYS_CancelAlarm(timers[i].alarm);
    timers[i].t = NULL; /* alarm object stays allocated for reuse */
    IRQ_Restore(lvl);
    return 0;
}
