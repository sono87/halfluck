/*
 * Message queues with libultra semantics: blocked threads sit in the
 * queue's own priority-ordered list (mtqueue/fullqueue) and sleep on their
 * per-thread LWP queue. Checking and sleeping happen with interrupts off,
 * so a wakeup from an IRQ (VI retrace, alarm) can never be lost.
 */
#include "shim.h"

static struct {
    OSMesgQueue *mq;
    OSMesg msg;
} events[OS_NUM_EVENTS];

static void q_insert(OSThread **q, OSThread *t)
{
    while (*q && (*q)->priority >= t->priority) q = &(*q)->next;
    t->next = *q;
    *q = t;
}

void shim_block_on(OSThread **q)
{
    OSThread *self = shim_self();
    q_insert(q, self);
    self->state = OS_STATE_WAITING;
    LWP_ThreadSleep(shim_st(self)->waitq);
    self->state = OS_STATE_RUNNING;
}

void shim_wake_one(OSThread **q)
{
    OSThread *t = *q;
    if (!t) return;
    *q = t->next;
    t->next = NULL;
    t->state = OS_STATE_RUNNABLE;
    LWP_ThreadSignal(shim_st(t)->waitq);
}

void osCreateMesgQueue(OSMesgQueue *mq, OSMesg *msg, s32 count)
{
    mq->mtqueue = NULL;
    mq->fullqueue = NULL;
    mq->validCount = 0;
    mq->first = 0;
    mq->msgCount = count;
    mq->msg = msg;
}

s32 osRecvMesg(OSMesgQueue *mq, OSMesg *msg, s32 flag)
{
    u32 lvl = IRQ_Disable();
    while (mq->validCount == 0) {
        if (flag == OS_MESG_NOBLOCK) {
            IRQ_Restore(lvl);
            return -1;
        }
        shim_block_on(&mq->mtqueue);
    }
    if (msg) *msg = mq->msg[mq->first];
    mq->first = (mq->first + 1) % mq->msgCount;
    mq->validCount--;
    shim_wake_one(&mq->fullqueue);
    IRQ_Restore(lvl);
    return 0;
}

s32 osSendMesg(OSMesgQueue *mq, OSMesg msg, s32 flag)
{
    u32 lvl = IRQ_Disable();
    while (mq->validCount >= mq->msgCount) {
        if (flag == OS_MESG_NOBLOCK) {
            IRQ_Restore(lvl);
            return -1;
        }
        shim_block_on(&mq->fullqueue);
    }
    mq->msg[(mq->first + mq->validCount) % mq->msgCount] = msg;
    mq->validCount++;
    shim_wake_one(&mq->mtqueue);
    IRQ_Restore(lvl);
    return 0;
}

s32 osJamMesg(OSMesgQueue *mq, OSMesg msg, s32 flag)
{
    u32 lvl = IRQ_Disable();
    while (mq->validCount >= mq->msgCount) {
        if (flag == OS_MESG_NOBLOCK) {
            IRQ_Restore(lvl);
            return -1;
        }
        shim_block_on(&mq->fullqueue);
    }
    mq->first = (mq->first + mq->msgCount - 1) % mq->msgCount;
    mq->msg[mq->first] = msg;
    mq->validCount++;
    shim_wake_one(&mq->mtqueue);
    IRQ_Restore(lvl);
    return 0;
}

void osSetEventMesg(OSEvent e, OSMesgQueue *mq, OSMesg msg)
{
    u32 lvl = IRQ_Disable();
    if (e < OS_NUM_EVENTS) {
        events[e].mq = mq;
        events[e].msg = msg;
    }
    IRQ_Restore(lvl);
}

void shim_post_event(OSEvent e)
{
    if (e < OS_NUM_EVENTS && events[e].mq) osSendMesg(events[e].mq, events[e].msg, OS_MESG_NOBLOCK);
}
