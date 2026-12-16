/* Thread introspection for the watchdog (tuxedo kernel structures). */
#include <tuxedo/thread.h>

void *host_kthread_self(void) { return KThreadGetSelf(); }

void host_kthread_regs(void *k, unsigned *pc, unsigned *lr, unsigned *sp)
{
    KThread *t = k;
    *pc = t->ctx.pc;
    *lr = t->ctx.lr;
    *sp = t->ctx.gpr[1];
}
