/*
 * Audio: the N64 audio microcode (aspMain, "ABI 1") run on the Broadway CPU,
 * and the N64 AI (audio interface) mapped onto the Wii AI DMA at 48 kHz.
 *
 * The game's libultra synthesizer builds an Acmd list per audio frame; the
 * scheduler hands it to the RSP as an M_AUDTASK. We execute that list here
 * against a private DMEM, which ends with the interleaved stereo frame saved
 * to RDRAM. osAiSetNextBuffer then resamples that frame (22050 Hz) into a
 * 48 kHz ring the AI DMA interrupt drains in 256-frame blocks.
 *
 * Command semantics follow the libultra ABI (PR/abi.h) as documented by the
 * long-standing HLE implementations of this microcode.
 */
#include "shim.h"
#include <ogc/audio.h>
#include "remaster_sfx.h"

void log_printf(const char *fmt, ...);

/* ------------------------------------------------------------ microcode */

#define DMEM_BASE 0x5C0
static s16 dmem16[4096] __attribute__((aligned(32))); /* 8 KB, generous */
#define DMEM8 ((u8 *)dmem16)
#define D16(a) ((s16 *)(DMEM8 + ((a) & 0x1FFE)))

static struct {
    u32 seg[16];
    u16 in, out, count;
    u16 dry_right, wet_left, wet_right;
    s16 dry, wet;
    s16 vol[2], target[2];
    s32 rate[2];
    u32 loop;
    s16 table[16 * 8];
} al;

static s16 rs_lut[64 * 4];

static inline s16 clamp16(s32 v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : (s16)v; }
static inline u32 align_up(u32 v, u32 a) { return (v + a - 1) & ~(a - 1); }
static inline void *rdram(u32 a)
{
    a = (al.seg[(a >> 24) & 15] + (a & 0xFFFFFF)) & 0x1FFFFFFF;
    return (void *)(a | 0x80000000u);
}

static void resample_lut_init(void)
{
    /* 4-tap Catmull-Rom between taps 1 and 2, 64 phases, Q15 */
    int p;
    for (p = 0; p < 64; p++) {
        float t = p / 64.0f, t2 = t * t, t3 = t2 * t;
        float c0 = 0.5f * (-t3 + 2 * t2 - t);
        float c1 = 0.5f * (3 * t3 - 5 * t2 + 2);
        float c2 = 0.5f * (-3 * t3 + 4 * t2 + t);
        float c3 = 0.5f * (t3 - t2);
        rs_lut[p * 4 + 0] = (s16)(c0 * 32767.0f);
        rs_lut[p * 4 + 1] = (s16)(c1 * 32767.0f);
        rs_lut[p * 4 + 2] = (s16)(c2 * 32767.0f);
        rs_lut[p * 4 + 3] = (s16)(c3 * 32767.0f);
    }
}

static void adpcm_residuals(s16 *dst, const s16 *src, const s16 *cb, s16 l1, s16 l2)
{
    const s16 *b1 = cb, *b2 = cb + 8;
    int i, j;
    for (i = 0; i < 8; i++) {
        s32 acc = (s32)src[i] << 11;
        acc += b1[i] * l1 + b2[i] * l2;
        for (j = 0; j < i; j++) acc += b2[j] * src[i - 1 - j];
        dst[i] = clamp16(acc >> 11);
    }
}

static void op_adpcm(u32 w0, u32 w1)
{
    u32 flags = (w0 >> 16) & 0xFF;
    s16 *state = rdram(w1);
    s16 last[16];
    u32 count = align_up(al.count, 32), di = al.in + DMEM_BASE, dout = al.out + DMEM_BASE;
    int i;
    if (flags & A_INIT) memset(last, 0, sizeof(last));
    else memcpy(last, (flags & A_LOOP) ? rdram(al.loop) : state, sizeof(last));
    memcpy(D16(dout), last, 32);
    dout += 32;
    while (count) {
        u8 hdr = DMEM8[di++ & 0x1FFF];
        int sc = hdr >> 4, rs = sc < 12 ? 12 - sc : 0;
        const s16 *cb = al.table + ((hdr & 15) << 4);
        s16 frame[16];
        s16 l1 = last[14], l2 = last[15];
        for (i = 0; i < 8; i++) {
            u8 b = DMEM8[di++ & 0x1FFF];
            frame[i * 2] = (s16)((b & 0xF0) << 8) >> rs;
            frame[i * 2 + 1] = (s16)((b & 0x0F) << 12) >> rs;
        }
        adpcm_residuals(last, frame, cb, l1, l2);
        adpcm_residuals(last + 8, frame + 8, cb, last[6], last[7]);
        memcpy(D16(dout), last, 32);
        dout += 32;
        count -= 32;
    }
    memcpy(state, last, 32);
}

static void op_resample(u32 w0, u32 w1)
{
    u32 flags = (w0 >> 16) & 0xFF, pitch = (w0 & 0xFFFF) << 1;
    u8 *state = rdram(w1);
    u32 ipos = (al.in + DMEM_BASE) >> 1, opos = (al.out + DMEM_BASE) >> 1, acc, n;
    s16 *s = dmem16;
    ipos -= 4;
    if (flags & A_INIT) {
        s[ipos] = s[ipos + 1] = s[ipos + 2] = s[ipos + 3] = 0;
        acc = 0;
    } else {
        memcpy(&s[ipos], state, 8);
        acc = *(u16 *)(state + 8);
    }
    for (n = align_up(al.count, 16) >> 1; n; n--) {
        const s16 *l = rs_lut + ((acc & 0xFC00) >> 8);
        s32 v = s[ipos & 4095] * l[0] + s[(ipos + 1) & 4095] * l[1] +
                s[(ipos + 2) & 4095] * l[2] + s[(ipos + 3) & 4095] * l[3];
        s[opos++ & 4095] = clamp16(v >> 15);
        acc += pitch;
        ipos += acc >> 16;
        acc &= 0xFFFF;
    }
    memcpy(state, &s[ipos & 4095], 8);
    *(u16 *)(state + 8) = (u16)acc;
}

typedef struct { s32 value, target, step; } Ramp;
static inline s16 ramp_step(Ramp *r)
{
    int reached;
    r->value += r->step;
    reached = r->step <= 0 ? r->value <= r->target : r->value >= r->target;
    if (reached) { r->value = r->target; r->step = 0; }
    return (s16)(r->value >> 16);
}

static void op_envmixer(u32 w0, u32 w1)
{
    u32 flags = (w0 >> 16) & 0xFF;
    s32 *sv = rdram(w1); /* our own 80-byte state layout */
    const s16 *in = D16(al.in + DMEM_BASE);
    s16 *dl = D16(al.out + DMEM_BASE), *dr = D16(al.dry_right + DMEM_BASE);
    s16 *wl = D16(al.wet_left + DMEM_BASE), *wr = D16(al.wet_right + DMEM_BASE);
    int aux = (flags & A_AUX) != 0;
    Ramp rp[2];
    s32 seq[2], rates[2], wet = al.wet, dry = al.dry;
    u32 y, ptr = 0;
    int x, k;
    if (flags & A_INIT) {
        for (k = 0; k < 2; k++) {
            rp[k].value = al.vol[k] << 16;
            rp[k].target = al.target[k] << 16;
            rates[k] = al.rate[k];
            seq[k] = al.vol[k] * al.rate[k];
        }
    } else {
        wet = sv[0]; dry = sv[1];
        rp[0].target = sv[2]; rp[1].target = sv[3];
        rates[0] = sv[4]; rates[1] = sv[5];
        seq[0] = sv[6]; seq[1] = sv[7];
        rp[0].value = sv[8]; rp[1].value = sv[9];
    }
    rp[0].step = rp[0].target - rp[0].value;
    rp[1].step = rp[1].target - rp[1].value;
    for (y = 0; y < al.count; y += 16) {
        for (k = 0; k < 2; k++)
            if (rp[k].step != 0) {
                seq[k] = (s32)(((s64)seq[k] * rates[k]) >> 16);
                rp[k].step = (seq[k] - rp[k].value) >> 3;
            }
        for (x = 0; x < 8; x++, ptr++) {
            s16 lv = ramp_step(&rp[0]), rv = ramp_step(&rp[1]);
            s32 smp = in[ptr];
            s16 g0 = clamp16((lv * dry + 0x4000) >> 15);
            s16 g1 = clamp16((rv * dry + 0x4000) >> 15);
            dl[ptr] = clamp16(dl[ptr] + ((smp * g0) >> 15));
            dr[ptr] = clamp16(dr[ptr] + ((smp * g1) >> 15));
            if (aux) {
                s16 g2 = clamp16((lv * wet + 0x4000) >> 15);
                s16 g3 = clamp16((rv * wet + 0x4000) >> 15);
                wl[ptr] = clamp16(wl[ptr] + ((smp * g2) >> 15));
                wr[ptr] = clamp16(wr[ptr] + ((smp * g3) >> 15));
            }
        }
    }
    sv[0] = wet; sv[1] = dry;
    sv[2] = rp[0].target; sv[3] = rp[1].target;
    sv[4] = rates[0]; sv[5] = rates[1];
    sv[6] = seq[0]; sv[7] = seq[1];
    sv[8] = rp[0].value; sv[9] = rp[1].value;
}

static void op_polef(u32 w0, u32 w1)
{
    u32 flags = (w0 >> 16) & 0xFF;
    s16 gain = (s16)(w0 & 0xFFFF);
    s16 *state = rdram(w1);
    s16 *dst = D16(al.out + DMEM_BASE);
    u32 di = al.in + DMEM_BASE, count = align_up(al.count, 16);
    s16 *h1 = al.table, *h2 = al.table + 8, h2b[8], l1, l2;
    int i, j;
    if (!count) return;
    if (flags & A_INIT) l1 = l2 = 0;
    else { l1 = state[2]; l2 = state[3]; }
    for (i = 0; i < 8; i++) { h2b[i] = h2[i]; h2[i] = (s16)(((s32)h2[i] * gain) >> 14); }
    do {
        s16 fr[8];
        for (i = 0; i < 8; i++, di += 2) fr[i] = *D16(di);
        for (i = 0; i < 8; i++) {
            s32 acc = fr[i] * gain + h1[i] * l1 + h2b[i] * l2;
            for (j = 0; j < i; j++) acc += h2[j] * fr[i - 1 - j];
            dst[i] = clamp16(acc >> 14);
        }
        l1 = dst[6]; l2 = dst[7];
        dst += 8;
        count -= 16;
    } while (count);
    memcpy(state, dst - 4, 8);
}

static u32 alist_cmds;

void n64audio_run(const u32 *list, u32 bytes)
{
    u32 n = bytes / 8, i;
    for (i = 0; i < n; i++) {
        u32 w0 = list[i * 2], w1 = list[i * 2 + 1];
        switch (w0 >> 24) {
        case A_SPNOOP: break;
        case A_ADPCM: op_adpcm(w0, w1); break;
        case A_CLEARBUFF:
            memset(DMEM8 + (((w0 & 0xFFFF) + DMEM_BASE) & 0x1FFF), 0, align_up(w1 & 0xFFFF, 4));
            break;
        case A_ENVMIXER: op_envmixer(w0, w1); break;
        case A_LOADBUFF: {
            u8 *dest = DMEM8 + ((al.in + DMEM_BASE) & 0x1FF8);
            unsigned bytes = align_up(al.count, 8);
            if (!wii_sfx_read(w1, dest, bytes))
                memcpy(dest, rdram(w1), bytes);
            break;
        }
        case A_RESAMPLE: op_resample(w0, w1); break;
        case A_SAVEBUFF:
            memcpy(rdram(w1), DMEM8 + ((al.out + DMEM_BASE) & 0x1FF8), align_up(al.count, 8));
            break;
        case A_SEGMENT: al.seg[(w1 >> 24) & 15] = w1 & 0xFFFFFF; break;
        case A_SETBUFF:
            if ((w0 >> 16) & A_AUX) {
                al.dry_right = w0 & 0xFFFF;
                al.wet_left = w1 >> 16;
                al.wet_right = w1 & 0xFFFF;
            } else {
                al.in = w0 & 0xFFFF;
                al.out = w1 >> 16;
                al.count = w1 & 0xFFFF;
            }
            break;
        case A_SETVOL: {
            u32 f = (w0 >> 16) & 0xFF;
            if (f & A_AUX) { al.dry = (s16)w0; al.wet = (s16)w1; }
            else {
                int lr = (f & A_LEFT) ? 0 : 1;
                if (f & A_VOL) al.vol[lr] = (s16)w0;
                else { al.target[lr] = (s16)w0; al.rate[lr] = (s32)w1; }
            }
            break;
        }
        case A_DMEMMOVE: {
            u32 c = w1 & 0xFFFF;
            if (c) memmove(DMEM8 + (((w1 >> 16) + DMEM_BASE) & 0x1FFF),
                           DMEM8 + (((w0 & 0xFFFF) + DMEM_BASE) & 0x1FFF), align_up(c, 4));
            break;
        }
        case A_LOADADPCM: {
            u32 c = w0 & 0xFFFF;
            if (c > sizeof(al.table)) c = sizeof(al.table);
            memcpy(al.table, rdram(w1), c);
            break;
        }
        case A_MIXER: {
            s16 g = (s16)w0;
            s16 *src = D16((w1 >> 16) + DMEM_BASE), *dst = D16((w1 & 0xFFFF) + DMEM_BASE);
            u32 k, c = align_up(al.count, 32) >> 1;
            for (k = 0; k < c; k++) dst[k] = clamp16(dst[k] + ((src[k] * g) >> 15));
            break;
        }
        case A_INTERLEAVE: {
            s16 *dst = D16(al.out + DMEM_BASE);
            const s16 *l = D16((w1 >> 16) + DMEM_BASE), *r = D16((w1 & 0xFFFF) + DMEM_BASE);
            u32 k, c = al.count >> 1;
            s16 tl[1024], tr[1024]; /* sources may overlap the destination */
            if (c > 1024) c = 1024;
            memcpy(tl, l, c * 2);
            memcpy(tr, r, c * 2);
            for (k = 0; k < c; k++) { dst[k * 2] = tl[k]; dst[k * 2 + 1] = tr[k]; }
            break;
        }
        case A_POLEF: op_polef(w0, w1); break;
        case A_SETLOOP: al.loop = w1; break;
        default: break;
        }
    }
    alist_cmds += n;
}

/* ------------------------------------------------------------- AI output */

#define RING 8192 /* 48 kHz stereo frames, ~170 ms */
#define BLK 256
static u32 ring[RING];
static volatile u32 ring_w, ring_r;
static u32 dma_buf[2][BLK] __attribute__((aligned(32)));
static int dma_cur;
static u32 ai_freq = 22050, last_push; /* last buffer, in input frames */
static u32 rs_phase; /* 16.16 position into the input stream */
static s16 prev_l, prev_r;
static int ai_started;
static volatile u32 underruns;

#include "remaster_music.h"

static void ai_dma_cb(void)
{
    u32 *b = dma_buf[dma_cur], i, r = ring_r, w = ring_w;
    for (i = 0; i < BLK; i++) {
        if (r == w) { b[i] = 0; underruns++; continue; }
        b[i] = ring[r];
        r = (r + 1) & (RING - 1);
    }
    ring_r = r;
    wii_music_mix(b, BLK);
    DCFlushRange(b, sizeof(dma_buf[0]));
    AUDIO_InitDMA((u32)b, sizeof(dma_buf[0]));
    dma_cur ^= 1;
}

static void ai_start(void)
{
    AUDIO_Init(NULL);
    AUDIO_SetDSPSampleRate(AI_SAMPLERATE_48KHZ);
    memset(dma_buf, 0, sizeof(dma_buf));
    DCFlushRange(dma_buf, sizeof(dma_buf));
    AUDIO_RegisterDMACallback(ai_dma_cb);
    AUDIO_InitDMA((u32)dma_buf[0], sizeof(dma_buf[0]));
    dma_cur = 1;
    AUDIO_StartDMA();
    resample_lut_init();
    ai_started = 1;
}

void n64audio_init(void)
{
    if (!ai_started) ai_start();
}

s32 osAiSetFrequency(u32 f)
{
    ai_freq = f ? f : 22050;
    if (!ai_started) ai_start();
    log_printf("audio: AI %u Hz -> 48000 Hz\n", (unsigned)ai_freq);
    return (s32)ai_freq;
}

/* resample one N64 frame (interleaved L/R s16) to 48 kHz into the ring;
 * the Wii AI takes each stereo frame as R then L */
s32 osAiSetNextBuffer(void *buf, u32 size)
{
    const s16 *s = buf;
    u32 n = size / 4, step = (u32)(((u64)ai_freq << 16) / 48000), w = ring_w;
    u32 lim = n << 16;
    if (!ai_started) return 0;
    while (rs_phase < lim) {
        u32 i = rs_phase >> 16, f = rs_phase & 0xFFFF;
        s32 l0 = i ? s[(i - 1) * 2] : prev_l, r0 = i ? s[(i - 1) * 2 + 1] : prev_r;
        s32 l1 = s[i * 2], r1 = s[i * 2 + 1];
        s32 l = l0 + (((l1 - l0) * (s32)f) >> 16), r = r0 + (((r1 - r0) * (s32)f) >> 16);
        u32 nw = (w + 1) & (RING - 1);
        if (nw == ring_r) break; /* full: drop */
        ring[w] = (u32)(u16)r << 16 | (u16)l;
        w = nw;
        rs_phase += step;
    }
    rs_phase = rs_phase >= lim ? rs_phase - lim : 0;
    if (n) { prev_l = s[(n - 1) * 2]; prev_r = s[(n - 1) * 2 + 1]; }
    ring_w = w;
    last_push = n;
    return 0;
}

/* Bytes left in the "current" AI buffer. The game sizes its next frame as
 * frameSize - this + slack, so report what is queued beyond the newest
 * buffer and a 512-sample safety margin: that keeps ~50 ms buffered. */
u32 osAiGetLength(void)
{
    u32 fill = (ring_w - ring_r) & (RING - 1);
    s32 in = (s32)(((u64)fill * ai_freq) / 48000) - (s32)last_push - 512;
    return in > 0 ? (u32)in * 4 : 0;
}

u32 osAiGetStatus(void) { return 0; }

void n64audio_stats(u32 *cmds, u32 *under, u32 *fill)
{
    *cmds = alist_cmds;
    *under = underruns;
    *fill = (ring_w - ring_r) & (RING - 1);
}
