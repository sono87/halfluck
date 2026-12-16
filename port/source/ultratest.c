extern const char *app_path(const char *);
/* Self-test for the libultra shim; results go to the log as PASS/FAIL lines. */
#include <malloc.h>
#include <stdio.h>
#include "../ultra/shim.h"
#include "log.h"
#include "ultratest.h"

static int fails, passes;

static void check(int ok, const char *what)
{
    if (ok) passes++;
    else fails++;
    log_printf("%s %s\n", ok ? "PASS" : "FAIL", what);
}

static u32 count_ms(u32 c0, u32 c1) { return (c1 - c0) / 46875; }

static OSMesgQueue doneQ;
static OSMesg doneBuf[8];

/* ---- T1: producer/consumer through a 4-deep queue ---- */
static OSMesgQueue pcQ;
static OSMesg pcBuf[4];
static OSThread prodT, consT;
static volatile int cons_ok;

static void producer(void *arg)
{
    int i;
    for (i = 0; i < 200; i++) osSendMesg(&pcQ, (OSMesg)i, OS_MESG_BLOCK);
    osSendMesg(&doneQ, (OSMesg)1, OS_MESG_BLOCK);
}

static void consumer(void *arg)
{
    int i, ok = 1;
    for (i = 0; i < 200; i++) {
        OSMesg m;
        osRecvMesg(&pcQ, &m, OS_MESG_BLOCK);
        if ((int)m != i) ok = 0;
    }
    cons_ok = ok;
    osSendMesg(&doneQ, (OSMesg)2, OS_MESG_BLOCK);
}

/* ---- T2: sending to a higher-priority waiter preempts the sender ---- */
static OSMesgQueue prQ;
static OSMesg prBuf[1];
static OSThread hiT, loT;
static volatile int hi_ran, preempted;

static void hi_thread(void *arg)
{
    osRecvMesg(&prQ, NULL, OS_MESG_BLOCK);
    hi_ran = 1;
    osSendMesg(&doneQ, (OSMesg)3, OS_MESG_BLOCK);
}

static void lo_thread(void *arg)
{
    hi_ran = 0;
    osSendMesg(&prQ, (OSMesg)0, OS_MESG_BLOCK);
    preempted = hi_ran; /* must already be 1 */
    osSendMesg(&doneQ, (OSMesg)4, OS_MESG_BLOCK);
}

static int gfx_hook_calls;
static void test_gfx_hook(OSTask *t) { gfx_hook_calls++; }

int ultra_selftest(const u8 *rom, u32 rom_size)
{
    char line[128];
    u32 c0, c1, ms;
    int i;

    fails = passes = 0;
    log_printf("--- libultra shim self-test ---\n");
    osCreateMesgQueue(&doneQ, doneBuf, 8);

    /* T1 */
    osCreateMesgQueue(&pcQ, pcBuf, 4);
    osCreateThread(&consT, 20, consumer, NULL, NULL, 20);
    osCreateThread(&prodT, 21, producer, NULL, NULL, 10);
    osStartThread(&consT);
    osStartThread(&prodT);
    osRecvMesg(&doneQ, NULL, OS_MESG_BLOCK);
    osRecvMesg(&doneQ, NULL, OS_MESG_BLOCK);
    check(cons_ok, "T1 200 messages in order through a 4-deep queue");

    /* T2 */
    osCreateMesgQueue(&prQ, prBuf, 1);
    osCreateThread(&hiT, 22, hi_thread, NULL, NULL, 20);
    osCreateThread(&loT, 23, lo_thread, NULL, NULL, 10);
    osStartThread(&hiT);
    osStartThread(&loT);
    osRecvMesg(&doneQ, NULL, OS_MESG_BLOCK);
    osRecvMesg(&doneQ, NULL, OS_MESG_BLOCK);
    check(preempted, "T2 osSendMesg to a higher-priority waiter preempts the sender");

    /* T3: VI retrace events */
    {
        static OSMesgQueue viQ;
        static OSMesg viBuf[8];
        osCreateMesgQueue(&viQ, viBuf, 8);
        osCreateViManager(OS_PRIORITY_VIMGR);
        osViSetEvent(&viQ, (OSMesg)0x29a, 1);
        osRecvMesg(&viQ, NULL, OS_MESG_BLOCK); /* align to a retrace */
        c0 = osGetCount();
        for (i = 0; i < 60; i++) osRecvMesg(&viQ, NULL, OS_MESG_BLOCK);
        c1 = osGetCount();
        osViSetEvent(NULL, NULL, 1);
        ms = count_ms(c0, c1);
        snprintf(line, sizeof(line), "T3 60 VI retrace events in %u ms (expect ~1000)", (unsigned)ms);
        check(ms > 950 && ms < 1060, line);
    }

    /* T4: one-shot and periodic timers */
    {
        static OSMesgQueue tQ;
        static OSMesg tBuf[8];
        static OSTimer tm;
        osCreateMesgQueue(&tQ, tBuf, 8);
        c0 = osGetCount();
        osSetTimer(&tm, OS_USEC_TO_CYCLES(100000), 0, &tQ, (OSMesg)1);
        osRecvMesg(&tQ, NULL, OS_MESG_BLOCK);
        ms = count_ms(c0, osGetCount());
        snprintf(line, sizeof(line), "T4a one-shot 100 ms timer fired after %u ms", (unsigned)ms);
        check(ms >= 99 && ms < 120, line);

        c0 = osGetCount();
        osSetTimer(&tm, 0, OS_USEC_TO_CYCLES(20000), &tQ, (OSMesg)2);
        for (i = 0; i < 5; i++) osRecvMesg(&tQ, NULL, OS_MESG_BLOCK);
        osStopTimer(&tm);
        ms = count_ms(c0, osGetCount());
        snprintf(line, sizeof(line), "T4b periodic 20 ms timer x5 took %u ms", (unsigned)ms);
        check(ms >= 99 && ms < 125, line);
        osRecvMesg(&tQ, NULL, OS_MESG_NOBLOCK); /* drain a racing tick */
    }

    /* T5: PI DMA from the ROM image */
    {
        static OSMesgQueue piCmdQ, piQ;
        static OSMesg piCmdBuf[8], piBuf[2];
        static OSIoMesg mb;
        OSMesg got;
        u8 *buf = memalign(32, 1024 * 1024);
        u32 t0;
        osCreatePiManager(OS_PRIORITY_PIMGR, &piCmdQ, piCmdBuf, 8);
        osCreateMesgQueue(&piQ, piBuf, 2);
        osPiStartDma(&mb, OS_MESG_PRI_NORMAL, OS_READ, 0x20, buf, 32, &piQ);
        osRecvMesg(&piQ, &got, OS_MESG_BLOCK);
        check(got == (OSMesg)&mb && buf[0] >= 0x20 && buf[0] < 0x7f,
              "T5a PI DMA of the ROM header reads its title");
        t0 = osGetCount();
        osPiStartDma(&mb, OS_MESG_PRI_NORMAL, OS_READ, 0x100000, buf, 1024 * 1024, &piQ);
        osRecvMesg(&piQ, NULL, OS_MESG_BLOCK);
        ms = count_ms(t0, osGetCount());
        snprintf(line, sizeof(line), "T5b 1 MB PI DMA matches the ROM (%u ms)", (unsigned)ms);
        check(memcmp(buf, rom + 0x100000, 1024 * 1024) == 0, line);
        {
            u32 w = 0;
            osPiReadIo(0, &w);
            check(w == 0x80371240, "T5c osPiReadIo(0) == 0x80371240");
        }
        free(buf);
    }

    /* T6: EEPROM round trip through a file on SD */
    {
        u8 wr[8] = {1, 2, 3, 4, 5, 6, 7, 8}, rd[8] = {0};
        FILE *f;
        shim_set_eeprom_path(app_path("selftest.eep"));
        check(osEepromProbe(NULL) == EEPROM_TYPE_4K, "T6a EEPROM probe reports 4 Kbit");
        osEepromWrite(NULL, 63, wr);
        shim_set_eeprom_path(app_path("selftest.eep")); /* force reload from SD */
        osEepromRead(NULL, 63, rd);
        f = fopen(app_path("selftest.eep"), "rb");
        check(memcmp(wr, rd, 8) == 0 && f != NULL, "T6b EEPROM block persists to SD and reads back");
        if (f) fclose(f);
        shim_set_eeprom_path(app_path("halfluck.eep"));
    }

    /* T7: interrupt mask */
    {
        OSIntMask m = osSetIntMask(OS_IM_NONE);
        OSIntMask inside = osGetIntMask();
        osSetIntMask(m);
        check(m == OS_IM_ALL && inside == OS_IM_NONE && osGetIntMask() == OS_IM_ALL,
              "T7 osSetIntMask disables and restores interrupts");
    }

    /* T8: controllers */
    {
        static OSMesgQueue siQ;
        static OSMesg siBuf[2];
        OSContStatus st[MAXCONTROLLERS];
        OSContPad pads[MAXCONTROLLERS];
        u8 bits = 0;
        osCreateMesgQueue(&siQ, siBuf, 2);
        osSetEventMesg(OS_EVENT_SI, &siQ, (OSMesg)0);
        osContInit(&siQ, &bits, st);
        osContStartReadData(&siQ);
        i = osRecvMesg(&siQ, NULL, OS_MESG_NOBLOCK);
        osContGetReadData(pads);
        snprintf(line, sizeof(line), "T8 controllers: pattern 0x%x, SI event %s, pad1 type 0x%x",
                 bits, i == 0 ? "posted" : "missing", st[0].type);
        check((bits & 1) && i == 0 && st[0].type == CONT_TYPE_NORMAL, line);
    }

    /* T9: address model */
    {
        static u32 static_var;
        void *heap = memalign(32, 64 * 1024);
        u32 ps = osVirtualToPhysical(&static_var), ph = osVirtualToPhysical(heap);
        snprintf(line, sizeof(line), "T9 static %08x heap %08x stay in segment 0 (< 0x01000000)",
                 (unsigned)ps, (unsigned)ph);
        check(ps < 0x01000000 && ph < 0x01000000 &&
                  osPhysicalToVirtual(ps) == (void *)&static_var,
              line);
        free(heap);
    }

    /* T10: RSP gfx task completes with SP then DP events */
    {
        static OSMesgQueue rcpQ;
        static OSMesg rcpBuf[4];
        static OSTask task;
        OSMesg a = 0, b = 0;
        osCreateMesgQueue(&rcpQ, rcpBuf, 4);
        osSetEventMesg(OS_EVENT_SP, &rcpQ, (OSMesg)1);
        osSetEventMesg(OS_EVENT_DP, &rcpQ, (OSMesg)2);
        shim_gfx_task_hook = test_gfx_hook;
        memset(&task, 0, sizeof(task));
        task.t.type = M_GFXTASK;
        osSpTaskLoad(&task);
        osSpTaskStartGo(&task);
        osRecvMesg(&rcpQ, &a, OS_MESG_NOBLOCK);
        osRecvMesg(&rcpQ, &b, OS_MESG_NOBLOCK);
        shim_gfx_task_hook = NULL;
        osSetEventMesg(OS_EVENT_SP, NULL, 0);
        osSetEventMesg(OS_EVENT_DP, NULL, 0);
        check(gfx_hook_calls == 1 && a == (OSMesg)1 && b == (OSMesg)2,
              "T10 gfx task runs the renderer hook, then posts SP and DP done");
    }

    log_printf("--- self-test: %d passed, %d failed ---\n", passes, fails);
    return fails;
}
