/*
 * C versions of the game's hand-written MIPS assembly, plus the N64 boot
 * entry points that the Wii build never runs but still links against.
 * Compiled with the game's flags (decomp headers only).
 */
#include <ultra64.h>

/* ------------------------------------------------------------ random.s */
/* 64-bit shift/xor generator; identical sequence to the N64 (doubleword ops). */

u64 g_randomSeed = 0xAB8D9F7781280783ULL;
u64 g_chrObjRandomSeed = 0xAB8D9F7781280783ULL;

static u32 rng_step(u64 *seed)
{
    u64 s = *seed;
    u64 a = (s << 63) >> 31;
    u64 b = (s << 31) >> 32;
    u64 c = (s << 44) >> 32;
    u64 x = (a | b) ^ c;
    x = ((x >> 20) & 0xfff) ^ x;
    *seed = x;
    return (u32)x;
}

u32 randomGetNext(void) { return rng_step(&g_randomSeed); }
u32 randomGetNextFrom(u64 *seed) { return rng_step(seed); }
/* the u32 argument arrives sign-extended in a 64-bit MIPS register */
void randomSetSeed(u32 seed) { g_randomSeed = (u64)(s64)(s32)seed + 1; }

/* --------------------------------------------------- game/chrObjRandom.s */
u32 chrObjRandomGetNext(void) { return rng_step(&g_chrObjRandomSeed); }
void chrObjRandomSetSeed(u32 seed) { g_chrObjRandomSeed = (u64)(s64)(s32)seed + 1; }

/* ---------------------------------------------- game/sub_GAME_7F01D1C0.s */
/* Run-length decoder for 1-bit masks (0xFF/0x00 bytes), rows of `width`. */
u8 *sub_GAME_7F01D1C0(u8 *src, s32 width, s32 rows, u8 *dst)
{
    s32 base = *src++;
    s32 t1, t2, n;
    u8 colour;

    do {
        t1 = *src++;
        if (t1 == 0xFF) {
            /* explicit row: alternating runs of 0xFF / 0x00 until 0xFF */
            colour = 0xFF;
            t1 = *src++;
            t2 = 0;
            while (t1 != 0xFF) {
                t2 += t1;
                for (n = t1; n > 0; n--) *dst++ = colour;
                t1 = *src++;
                colour ^= 0xFF;
            }
            for (; t2 < width; t2++) *dst++ = colour;
            rows -= 1;
        } else {
            /* repeated rows: (t1>>5)+1 rows of [run of 0xFF][zeros] */
            s32 lead = (t1 & 0x1F) + base;
            s32 count = (t1 >> 5) + 1;
            rows -= count;
            do {
                for (n = lead; n > 0; n--) *dst++ = 0xFF;
                for (n = width - lead; n > 0; n--) *dst++ = 0;
            } while (--count > 0);
        }
    } while (rows > 0);
    return src;
}

/* ------------------------------------------------------------- getra.s */
/* Debug helper that scanned MIPS prologues; not meaningful on PowerPC. */
u32 getReturnAddress(void) { return 0; }

/* ------------------------------------------- boot.s / TLB / FPU / rmon */
/* init() is the N64 cold-boot path (inflate the data segment, install the TLB
 * miss handler, set the FPU). The Wii DOL loader has already done the
 * equivalent, so port/game/wii_boot.c starts mainproc directly. These keep
 * init() linkable. */
u32 get_csegmentSegmentStart(void) { return 0; }
u32 get_cdataSegmentRomStart(void) { return 0; }
u32 get_cdataSegmentRomEnd(void) { return 0; }
u32 get_inflateSegmentRomStart(void) { return 0; }
u32 get_inflateSegmentRomEnd(void) { return 0; }
u32 jump_decompressfile(u32 source, u32 target, u32 buffer) { return 0; }
void initTLBPrepareContext(void) {}
void resolve_TLBaddress_for_InvalidHit(void) {}
u32 __osGetFpcCsr(void) { return 0; }
u32 __osSetFpcCsr(u32 v) { return 0; }

/* Remote debugger thread: retail returns "not detected" immediately. */
void rmonMain(void *arg)
{
    for (;;) osStopThread(NULL);
}
