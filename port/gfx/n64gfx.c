/*
 * N64 Fast3D display lists -> GX (see n64gfx.h).
 *
 * Division of labour (Factor 5 style: let each unit do what it is good at):
 *  - CPU  : the RSP part. Vertex transform by the N64 MVP, F3D lighting,
 *           texgen and fog alpha, done in float like the microcode does in
 *           fixed point. Broadway is ~10x the RSP clock, so this is cheap.
 *  - GX   : rasterisation. Positions are sent as clip coordinates through a
 *           projection that only remaps depth, so GX does the w divide,
 *           perspective-correct texturing, hardware clipping, Z and TEV.
 *           guPerspective's z row is affine in w, which makes the remap exact.
 *  - TMEM : emulated bit-exact (4 KB, odd-line swaps, TLUT copies); textures
 *           are decoded from it once and cached as GX textures in MEM2.
 *  - TEV  : the colour combiner (A-B)*C+D in one or two TEV stages using the
 *           lerp form d + a + c*(b-a); compiled per combiner/othermode key.
 */
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <math.h>
#include <string.h>
#include <malloc.h>
#include "n64gfx.h"
#include "log.h"
#include "wii_mem.h"
#include "texture_pack.h"
#include "dam_world.h"

N64GfxStats n64gfx_stats;
void (*n64gfx_frame_hook)(void);
static int render_hd = 1;
static unsigned graphics_mode_notice;

/* ------------------------------------------------------------ helpers */

#define RD32(a) (*(volatile u32 *)(a))
static inline u8 *n64ptr(u32 phys) { return (u8 *)(0x80000000u | (phys & 0x00FFFFFFu)); }

static u32 segtab[16];
static inline u32 seg_addr(u32 a) { return (segtab[(a >> 24) & 15] + (a & 0x00FFFFFF)) & 0x00FFFFFF; }

/* -------------------------------------------------------------- state */

typedef struct {
    float x, y, z, w; /* clip coordinates (CPU path) or model coordinates (hw) */
    float s, t;       /* scaled texture coordinates, 10.5 units as floats */
    u8 r, g, b, a;
    u8 mode;          /* projection kind at load time (PM_*) */
    u8 hw;            /* 1: x,y,z are model space, transformed by GX matrix mid */
    u32 mid;          /* matrix id (ring entry) for hw vertices */
} Vert;

enum { PM_PERSP, PM_ORTHO, PM_SCREEN };

typedef struct { float col[3]; float dir[3]; } Light;

typedef struct {
    u8 fmt, siz, palette, cmt, cms, maskt, masks, shiftt, shifts;
    u16 line, tmem;
    u16 uls, ult, lrs, lrt; /* 10.2 */
} Tile;

static struct {
    float mv[10][4][4];
    int mvtop;
    float proj[4][4];
    float mvp[4][4];
    int mvp_dirty;
    int projmode;          /* PM_PERSP / PM_ORTHO, from the projection matrix */
    float zA, zB;          /* z_clip = zA * w + zB in perspective mode */
    Vert v[64];
    Light lights[8];
    int numlights;
    float lookat[2][3];
    int lights_dirty;
    float lm[8][3], lam[2][3]; /* lights / lookat in model space */
    u32 geom;
    s16 vp_scale[4], vp_trans[4];
    float fog_m, fog_o;
    /* G_TEXTURE */
    float tex_sc_s, tex_sc_t;
    int tex_tile, tex_on;
    /* RDP */
    u32 om_h, om_l;
    u32 comb_hi, comb_lo;
    u8 prim[4] __attribute__((aligned(4))), env[4] __attribute__((aligned(4))), fogc[4] __attribute__((aligned(4))), blend[4] __attribute__((aligned(4)));
    u8 prim_lodfrac;
    u32 fillcolor;
    u16 primdepth;
    u32 timg, timg_w;
    u8 timg_siz;
    u32 cimg, cimg_w, zimg;
    u8 cimg_siz;
    Tile tile[8];
    float sc_ulx, sc_uly, sc_lrx, sc_lry;
    u32 rdphalf1, rdphalf2;
} st;

static u8 tmem[4096] ATTRIBUTE_ALIGN(32);

/* ------------------------------------------------------------- output */

static GXRModeObj *g_rmode;
static void *g_xfb[3];
static u32 xfb_cfb[3] = {0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
static u32 xfb_age[3], present_serial;
static int dam_frame;
static float efb_sx = 2.0f, efb_sy = 2.0f; /* N64 pixels -> EFB pixels */
static u32 fb_w = 320, fb_h = 240;

typedef struct { f32 x, y, z; u32 c; f32 u0, v0, u1, v1; u8 mi; } OutV;
#define MAXOUT (3 * 1024)
static OutV outv[MAXOUT];
static int nout;
static int batch_mode = -1;   /* PM_* of the vertices in outv */
static int state_dirty = 1;   /* RDP/TEV state must be re-sent before the next batch */

typedef struct {
    int valid;
    float scale_u, scale_v;   /* multiply s/32 (texels) -> normalised */
    float off_u, off_v;       /* texel offset (tile ul, filter centre) */
    float shf_s, shf_t;       /* tile shift factors */
} TexXf;
static TexXf texxf[2];

/* ------------------------------------------------------- matrix maths */

static void mtx_mul(float r[4][4], float a[4][4], float b[4][4])
{
    float t[4][4];
    int i, j;
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++)
            t[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j] + a[i][3] * b[3][j];
    memcpy(r, t, sizeof(t));
}

static void mtx_load_n64(float m[4][4], u32 phys)
{
    const u8 *p = n64ptr(phys);
    int i, j;
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++) {
            s16 hi = *(const s16 *)(p + (i * 4 + j) * 2);
            u16 lo = *(const u16 *)(p + 32 + (i * 4 + j) * 2);
            m[i][j] = (float)((s32)((u32)(u16)hi << 16 | lo)) * (1.0f / 65536.0f);
        }
}

static void update_projinfo(void)
{
    float (*p)[4] = st.proj;
    if (fabsf(p[0][3]) < 1e-6f && fabsf(p[1][3]) < 1e-6f && fabsf(p[2][3]) < 1e-6f &&
        fabsf(p[3][3] - 1.0f) < 1e-4f) {
        st.projmode = PM_ORTHO;
    } else {
        /* z_clip = p22*ze + p32, w = p23*ze + p33  ->  z = zA*w + zB */
        /* GE loads projection*view as one matrix, so the z and w columns hold
        * the view rotation too: z = zA*w + zB still holds, but the ratio must
        * come from the row with the largest w term. Row 2 alone (world z)
        * goes to ~0 when the camera looks along the world X axis, which gave
        * a garbage depth range and a one-frame view through the near scenery
        * (Dam wall walkway and every other straight east/west corridor). */
        int r = 2;
        if (fabsf(p[0][3]) > fabsf(p[r][3])) r = 0;
        if (fabsf(p[1][3]) > fabsf(p[r][3])) r = 1;
        float a = p[r][3], b = p[3][3];
        st.projmode = PM_PERSP;
        if (fabsf(a) < 1e-9f) a = -1.0f;
        st.zA = p[r][2] / a;
        st.zB = p[3][2] - st.zA * b;
    }
}

/* ------------------------------------------------ hardware transform
 * Vertices go to GX in model space; each carries a position-matrix index
 * (GX_VA_PTNMTXIDX). Matrices are the N64 MVP rows for x, y and -w (or z in
 * ortho), so GX produces exactly the clip coordinates the CPU path used to.
 * Slot 0 holds identity for pre-transformed vertices (sky, rects); slots 1..9
 * are a cache of recent MVPs, reloaded only when not referenced by the batch
 * still being collected. */
typedef struct { Mtx m; u32 id; } MtxEnt;
#define MRING 256
static MtxEnt mring[MRING];
static u32 mring_next = 1, cur_mid;
static int cur_mid_ok;
static u32 slot_mid[10];
static u16 slot_busy = 1;

static u32 mvp_to_ring(void)
{
    float (*m)[4] = st.mvp;
    u32 id = mring_next++;
    MtxEnt *e = &mring[id & (MRING - 1)];
    int j, r2 = st.projmode == PM_PERSP ? 3 : 2;
    float sg = st.projmode == PM_PERSP ? -1.0f : 1.0f;
    for (j = 0; j < 4; j++) {
        e->m[0][j] = m[j][0];
        e->m[1][j] = m[j][1];
        e->m[2][j] = sg * m[j][r2];
    }
    e->id = id;
    return id;
}

/* GX matrix index for a vertex, loading its MVP into a free slot if needed;
 * -1 when every slot is referenced by the pending batch */
static int slot_for(const Vert *v)
{
    int i;
    if (!v->hw) return 0;
    for (i = 1; i < 10; i++)
        if (slot_mid[i] == v->mid) { slot_busy |= 1 << i; return i * 3; }
    for (i = 1; i < 10; i++)
        if (!(slot_busy & (1 << i))) {
            MtxEnt *e = &mring[v->mid & (MRING - 1)];
            GX_LoadPosMtxImm(e->m, GX_PNMTX0 + i * 3);
            slot_mid[i] = v->mid;
            slot_busy |= 1 << i;
            return i * 3;
        }
    return -1;
}

/* ---------------------------------------------------------- batching */

static void apply_state(void);
static void sh_proj(float m[4][4], int type);
static int proj_sky; /* current PM_PERSP batch is the sky (see op 0x0E) */
static void sh_viewport(float x, float y, float w, float h);

static void flush_(void);
static void flush(void)
{
    u64 t0;
    if (nout == 0) return;
    t0 = gettime();
    flush_();
    n64gfx_stats.flush_ticks += gettime() - t0;
}
static void flush_(void)
{
    int i;
    if (state_dirty) apply_state();

    if (batch_mode == PM_SCREEN) {
        Mtx44 o;
        guOrtho(o, 0.0f, (f32)fb_h, 0.0f, (f32)fb_w, 0.0f, 1.0f);
        /* z: vertices carry depth-1 in [-1,0] directly */
        o[2][2] = 1.0f;
        o[2][3] = 0.0f;
        sh_proj(o, GX_ORTHOGRAPHIC);
        sh_viewport(0.0f, 0.0f, (f32)g_rmode->fbWidth, (f32)g_rmode->efbHeight);
    } else {
        Mtx44 m;
        float vsx = st.vp_scale[0] / 4.0f, vsy = st.vp_scale[1] / 4.0f;
        float vtx = st.vp_trans[0] / 4.0f, vty = st.vp_trans[1] / 4.0f;
        memset(m, 0, sizeof(m));
        m[0][0] = 1.0f;
        m[1][1] = 1.0f;
        if (batch_mode == PM_PERSP) {
            /* GX: z' = m22*Z + m23 with Z = -w; want z' = (z - w)/2 */
            m[2][2] = (1.0f - st.zA) * 0.5f;
            m[2][3] = st.zB * 0.5f;
            if ((st.om_l & 0xC00) == 0xC00) {
                /* ZMODE_DEC (road markings, posters...): the RDP lets coplanar decals
                 * win the depth test; pull them ~0.3% towards the camera instead */
                m[2][2] *= 1.003f;
                m[2][3] *= 1.003f;
            }
            if (proj_sky) {
                /* sky: constant depth just in front of the far plane for any w, so
                 * nothing of it is clipped (the RDP has no far clip) */
                float wf = m[2][2] != 1.0f ? m[2][3] / (m[2][2] - 1.0f) : 0.0f;
                float wn = m[2][2] != 0.0f ? m[2][3] / m[2][2] : 0.0f;
                float rf = (wf > 0) ? -m[2][2] + m[2][3] / wf : -m[2][2];
                float rn = (wn > 0) ? -m[2][2] + m[2][3] / wn : rf;
                m[2][2] = -(rf + (rn - rf) * 0.001f);
                m[2][3] = 0.0f;
            }
            else if (m[2][2] < 0.0f) {
                /* the RDP has no far clip but the Wii does: move the far plane to
                 * infinity (all depths shift equally, see dam_world.c) */
                m[2][2] = 0.0f;
            }
            m[3][2] = -1.0f;
            sh_proj(m, GX_PERSPECTIVE);
        } else {
            m[2][2] = 0.4995f;
            m[2][3] = -0.5f;
            m[3][3] = 1.0f;
            sh_proj(m, GX_ORTHOGRAPHIC);
        }
        if (vsx < 0) vsx = -vsx;
        if (vsy < 0) vsy = -vsy;
        sh_viewport((vtx - vsx) * efb_sx, (vty - vsy) * efb_sy, 2.0f * vsx * efb_sx, 2.0f * vsy * efb_sy);
    }

    GX_Begin(GX_TRIANGLES, GX_VTXFMT1, nout);
    for (i = 0; i < nout; i++) {
        OutV *o = &outv[i];
        GX_MatrixIndex1x8(o->mi);
        GX_Position3f32(o->x, o->y, o->z);
        GX_Color1u32(o->c);
        GX_TexCoord2f32(o->u0, o->v0);
        GX_TexCoord2f32(o->u1, o->v1);
    }
    GX_End();
    n64gfx_stats.batches++;
    nout = 0;
    slot_busy = 1;
}

static inline void state_changed(void)
{
    flush();
    state_dirty = 1;
}

/* ============================================================ TEXTURES */

enum { FMT_RGBA, FMT_YUV, FMT_CI, FMT_IA, FMT_I };
enum { SIZ_4, SIZ_8, SIZ_16, SIZ_32 };

static inline u16 tmem16(u32 a) { return (u16)(tmem[a & 0xFFF] << 8 | tmem[(a + 1) & 0xFFF]); }

/* TMEM content tags: every load hashes what it wrote once (word-wise) and
 * stamps that hash, mixed with the load's start, on each 8-byte TMEM line.
 * A texture bind then only combines the stamps of the lines it covers
 * instead of re-hashing up to 6 KB of TMEM per bind. */
static u32 tmem_gen = 1;   /* bumped on every TMEM load (bind memo) */
static float sky_ymin, sky_ymax; static int sky_n, fill_n; static float fill_ymin, fill_ymax;

/* ---- TMEM management (Flipper-style: no byte emulation on the hot path).
 * The game reloads every texture into TMEM each time it is used. Instead of
 * copying those bytes, a load only hashes its source (32-bit, two lanes) and
 * records which qword range of TMEM now holds content with that hash. A
 * texture's identity is the set of region hashes it covers. The actual copy
 * into the emulated TMEM is deferred and only replayed when a texture misses
 * the cache and must be decoded (or at the end of the task). */
typedef struct { u16 q0, q1; u32 h; } TReg;
#define MAXREG 48
static TReg treg[MAXREG];
static int ntreg;
static u16 tmem_texture[512];

static u32 hash_src(u32 h, const u8 *p, u32 n)
{
    const u32 *w = (const u32 *)((u32)p & ~3u);
    const u32 *e = (const u32 *)(((u32)p + n + 3) & ~3u);
    u32 h2 = h ^ 0x9E3779B9u;
    while (w + 2 <= e) {
        h = (h ^ w[0]) * 0x01000193u;
        h2 = (h2 ^ w[1]) * 0x01000193u;
        w += 2;
    }
    if (w < e) h = (h ^ *w) * 0x01000193u;
    return h ^ (h2 * 0x85EBCA6Bu) ^ (h >> 13);
}

/* LOADBLOCK sources are mostly the same textures every frame: reuse the hash
 * when address, size and 8 sampled words match; full re-hash every 32 tasks */
typedef struct { const u8 *p; u32 n, seed, h, task; u32 smp[8]; } SrcMemo;
static SrcMemo smemo[256];
static u32 hash_src_memo(u32 seed, const u8 *p, u32 n)
{
    SrcMemo *e;
    u32 smp[8], k, step;
    if (n < 512) return hash_src(seed, p, n);
    e = &smemo[(((u32)p >> 4) ^ ((u32)p >> 12) ^ n) & 255];
    step = (n / 8) & ~3u;
    for (k = 0; k < 8; k++) smp[k] = *(const u32 *)(((u32)p + k * step + step / 2) & ~3u);
    if (e->p == p && e->n == n && e->seed == seed && n64gfx_stats.tasks - e->task < 32 && !memcmp(smp, e->smp, sizeof(smp)))
        return e->h;
    e->p = p; e->n = n; e->seed = seed; e->task = n64gfx_stats.tasks;
    memcpy(e->smp, smp, sizeof(smp));
    e->h = hash_src(seed, p, n);
    return e->h;
}

static void treg_set1(u32 a, u32 b, u32 h)
{
    TReg out[MAXREG + 2];
    int n = 0, i, ins = 0;
    for (i = 0; i < ntreg; i++) {
        TReg r = treg[i];
        if (r.q1 <= a) { out[n++] = r; continue; }
        if (r.q0 >= b) {
            if (!ins) { out[n].q0 = a; out[n].q1 = b; out[n].h = h; n++; ins = 1; }
            out[n++] = r;
            continue;
        }
        if (r.q0 < a) { out[n].q0 = r.q0; out[n].q1 = a; out[n].h = r.h; n++; }
        if (!ins) { out[n].q0 = a; out[n].q1 = b; out[n].h = h; n++; ins = 1; }
        if (r.q1 > b) { out[n].q0 = b; out[n].q1 = r.q1; out[n].h = r.h; n++; }
    }
    if (!ins) { out[n].q0 = a; out[n].q1 = b; out[n].h = h; n++; }
    while (n > MAXREG) { /* merge the first two (identity stays exact: both hashes kept) */
        out[0].h = (out[0].h * 31u) ^ out[1].h ^ ((u32)out[0].q1 << 16);
        out[0].q1 = out[1].q1;
        memmove(&out[1], &out[2], (n - 2) * sizeof(TReg));
        n--;
    }
    memcpy(treg, out, n * sizeof(TReg));
    ntreg = n;
}

/* record that TMEM bytes [start, start+len) now hold content with hash h */
static void tmem_tag_id(u32 start, u32 len, u32 h, unsigned id)
{
    u32 q0 = (start & 0xFFF) >> 3, nq = (len + (start & 7) + 7) >> 3;
    if (nq == 0) return;
    if (nq > 512) nq = 512;
    for (u32 i = 0; i < nq; ++i) tmem_texture[(q0 + i) & 511] = id;
    if (q0 + nq > 512) {
        treg_set1(q0, 512, h);
        treg_set1(0, q0 + nq - 512, h ^ 0x5bd1e995u);
    } else
        treg_set1(q0, q0 + nq, h);
    tmem_gen++;
}

static void tmem_tag(u32 start, u32 len, u32 h)
{
    tmem_tag_id(start, len, h, 0);
}

static u64 key_range(u64 key, u32 a, u32 b, u32 off)
{
    int i;
    for (i = 0; i < ntreg; i++) {
        const TReg *r = &treg[i];
        u32 lo, hi;
        if (r->q1 <= a) continue;
        if (r->q0 >= b) break;
        lo = r->q0 > a ? r->q0 : a;
        hi = r->q1 < b ? r->q1 : b;
        key = (key ^ r->h ^ ((u64)(lo - a + off) << 32) ^ ((u64)(hi - a + off) << 48)) * 0x100000001B3ULL;
    }
    return key;
}

/* key over TMEM bytes [start, start+len) */
static u64 tmem_key(u64 key, u32 start, u32 len)
{
    u32 q0 = (start & 0xFFF) >> 3, nq = (len + (start & 7) + 7) >> 3;
    if (nq > 512) nq = 512;
    key ^= (u64)nq << 20;
    if (q0 + nq > 512) {
        key = key_range(key, q0, 512, 0);
        return key_range(key, 0, q0 + nq - 512, 512 - q0);
    }
    return key_range(key, q0, q0 + nq, 0);
}

/* deferred copies, replayed in order by tmem_materialize() */
enum { PL_BLOCK, PL_TILE, PL_TLUT };
typedef struct {
    u8 kind, t, timg_siz, contig;
    u16 f0, f1;              /* qword footprint (bounding) */
    u32 timg, timg_w;
    Tile tile;
    u32 a, b, c, d;
} PLoad;
#define MAXPEND 128
static PLoad pend[MAXPEND];
static int npend;

static void load_block_(int t, u32 uls, u32 ult, u32 lrs, u32 dxt);
static void load_tile_(int t, u32 uls, u32 ult, u32 lrs, u32 lrt);
static void load_tlut_(int t, u32 uls, u32 ult, u32 lrs);

static void tmem_materialize(void)
{
    int i;
    u32 timg = st.timg, timg_w = st.timg_w;
    u8 timg_siz = st.timg_siz;
    for (i = 0; i < npend; i++) {
        PLoad *l = &pend[i];
        Tile save = st.tile[l->t];
        st.timg = l->timg; st.timg_w = l->timg_w; st.timg_siz = l->timg_siz;
        st.tile[l->t] = l->tile;
        if (l->kind == PL_BLOCK) load_block_(l->t, l->a, l->b, l->c, l->d);
        else if (l->kind == PL_TILE) load_tile_(l->t, l->a, l->b, l->c, l->d);
        else load_tlut_(l->t, l->a, l->b, l->c);
        st.tile[l->t] = save;
    }
    npend = 0;
    st.timg = timg; st.timg_w = timg_w; st.timg_siz = timg_siz;
}

static void pend_add(int kind, int t, u32 a, u32 b, u32 c, u32 d, u32 f0, u32 f1, int contig)
{
    PLoad *l;
    int i, n = 0;
    if (contig && f1 <= 512) {
        /* earlier loads entirely overwritten by this one are dead */
        for (i = 0; i < npend; i++) {
            PLoad *o = &pend[i];
            if (o->f1 <= 512 && o->f0 >= f0 && o->f1 <= f1 && o->f1 > o->f0) continue;
            if (n != i) pend[n] = *o;
            n++;
        }
        npend = n;
    }
    if (npend == MAXPEND) tmem_materialize();
    l = &pend[npend++];
    l->kind = kind; l->t = t; l->timg = st.timg; l->timg_w = st.timg_w; l->timg_siz = st.timg_siz;
    l->tile = st.tile[t];
    l->a = a; l->b = b; l->c = c; l->d = d;
    l->f0 = f0; l->f1 = f1; l->contig = contig;
}

static void load_block(int t, u32 uls, u32 ult, u32 lrs, u32 dxt)
{
    Tile *ti = &st.tile[t];
    u64 t0 = gettime();
    u32 bpp_shift = st.timg_siz;
    u32 texels = lrs >= uls ? lrs - uls + 1 : 0;
    u32 bytes = (bpp_shift == SIZ_4) ? texels / 2 : texels << (bpp_shift - 1);
    const u8 *src = n64ptr(st.timg) + ((ult * st.timg_w + uls) << bpp_shift >> 1);
    u32 qwords = (bytes + 7) >> 3, dst = ti->tmem * 8, h;
    if (qwords > 512) qwords = 512;
    h = hash_src_memo(0x811C9DC5u ^ (PL_BLOCK << 28) ^ (st.timg_siz << 24) ^ (dxt << 12) ^ qwords, src, qwords * 8);
    unsigned id = !uls && !ult && st.timg_w == 1 ? texture_pack_id(src) : 0;
    if (st.timg_siz == SIZ_32) {
        tmem_tag_id(dst & 0x7FF, qwords * 4, h ^ 1, id);
        tmem_tag_id(0x800 | (dst & 0x7FF), qwords * 4, h ^ 2, id);
        pend_add(PL_BLOCK, t, uls, ult, lrs, dxt, 0, 0x10000, 0);
    } else {
        tmem_tag_id(dst, qwords * 8, h, id);
        pend_add(PL_BLOCK, t, uls, ult, lrs, dxt, dst >> 3, (dst >> 3) + qwords, 1);
    }
    n64gfx_stats.load_ticks += gettime() - t0;
}

static void load_tile(int t, u32 uls, u32 ult, u32 lrs, u32 lrt)
{
    Tile *ti = &st.tile[t];
    u64 t0 = gettime();
    u32 x0 = uls >> 2, y0 = ult >> 2, x1 = lrs >> 2, y1 = lrt >> 2, y, h;
    u32 siz = st.timg_siz, rowbytes, span;
    if (x1 < x0 || y1 < y0 || y1 - y0 > 1024 || x1 - x0 > 1024) return;
    rowbytes = (siz == SIZ_4) ? (x1 - x0 + 1) / 2 : (x1 - x0 + 1) << (siz - 1);
    h = 0x811C9DC5u ^ (PL_TILE << 28) ^ (siz << 24) ^ (ti->line << 12) ^ (x0 & 1);
    for (y = y0; y <= y1; y++)
        h = hash_src(h, n64ptr(st.timg) + ((y * st.timg_w + x0) << siz >> 1), rowbytes);
    if (siz == SIZ_32) {
        tmem_tag((ti->tmem * 8) & 0x7FF, (y1 - y0 + 1) * ti->line * 8, h ^ 1);
        tmem_tag(0x800 | ((ti->tmem * 8) & 0x7FF), (y1 - y0 + 1) * ti->line * 8, h ^ 2);
        pend_add(PL_TILE, t, uls, ult, lrs, lrt, 0, 0x10000, 0);
    } else {
        span = (y1 - y0) * ti->line * 8 + rowbytes;
        tmem_tag(ti->tmem * 8, span, h);
        pend_add(PL_TILE, t, uls, ult, lrs, lrt, ti->tmem, ti->tmem + ((span + 7) >> 3),
                 rowbytes == ti->line * 8u || y0 == y1);
    }
    n64gfx_stats.load_ticks += gettime() - t0;
}

static void load_tlut(int t, u32 uls, u32 ult, u32 lrs)
{
    Tile *ti = &st.tile[t];
    u32 n = lrs >= uls ? ((lrs - uls) >> 2) + 1 : 0, h;
    const u8 *src = n64ptr(st.timg) + ((((ult >> 2) * st.timg_w + (uls >> 2)) << st.timg_siz) >> 1);
    if (n > 256) n = 256;
    h = hash_src(0x811C9DC5u ^ (PL_TLUT << 28) ^ n, src, n * 2);
    tmem_tag(ti->tmem * 8, n * 8, h);
    pend_add(PL_TLUT, t, uls, ult, lrs, 0, ti->tmem, ti->tmem + n, 1);
}

static void load_block_(int t, u32 uls, u32 ult, u32 lrs, u32 dxt)
{
    Tile *ti = &st.tile[t];
    u32 bpp_shift = st.timg_siz; /* 0:4b 1:8b 2:16b 3:32b */
    u32 texels = lrs >= uls ? lrs - uls + 1 : 0;
    u32 bytes = (bpp_shift == SIZ_4) ? texels / 2 : texels << (bpp_shift - 1);
    const u8 *src = n64ptr(st.timg) + ((ult * st.timg_w + uls) << bpp_shift >> 1);
    u32 qwords = (bytes + 7) >> 3, j;
    if (qwords > 512) qwords = 512; /* 4 KB of TMEM */
    u32 dst = ti->tmem * 8;
    if (st.timg_siz == SIZ_32) {
        /* 32-bit: RG to the low half, BA to the high half of TMEM */
        for (j = 0; j < qwords; j++) {
            u32 odd = ((j * dxt) >> 11) & 1;
            int k;
            for (k = 0; k < 2; k++) {
                const u8 *s = src + j * 8 + k * 4;
                u32 a = (dst + j * 4 + k * 2) ^ (odd ? 4 : 0);
                tmem[a & 0x7FF] = s[0];
                tmem[(a + 1) & 0x7FF] = s[1];
                tmem[0x800 | (a & 0x7FF)] = s[2];
                tmem[0x800 | ((a + 1) & 0x7FF)] = s[3];
            }
        }
        return;
    }
    for (j = 0; j < qwords; j++) {
        u32 odd = dxt ? ((j * dxt) >> 11) & 1 : 0;
        u32 d = (dst + j * 8) & 0xFFF;
        const u8 *s = src + j * 8;
        if (odd) {
            memcpy(&tmem[d], s + 4, 4);
            memcpy(&tmem[d + 4], s, 4);
        } else {
            memcpy(&tmem[d], s, 8);
        }
    }
}

static void load_tile_(int t, u32 uls, u32 ult, u32 lrs, u32 lrt)
{
    Tile *ti = &st.tile[t];
    u32 x0 = uls >> 2, y0 = ult >> 2, x1 = lrs >> 2, y1 = lrt >> 2, y;
    if (x1 < x0 || y1 < y0 || y1 - y0 > 1024 || x1 - x0 > 1024) return;
    u32 siz = st.timg_siz;
    u32 rowbytes = (siz == SIZ_4) ? (x1 - x0 + 1) / 2 : (x1 - x0 + 1) << (siz - 1);
    for (y = y0; y <= y1; y++) {
        const u8 *src = n64ptr(st.timg) + ((y * st.timg_w + x0) << siz >> 1);
        u32 row = y - y0;
        u32 i;
        if (siz == SIZ_32) {
            u32 base = ti->tmem * 8 + row * ti->line * 8;
            for (i = 0; i < x1 - x0 + 1; i++) {
                u32 a = (base + i * 2) ^ ((row & 1) ? 4 : 0);
                tmem[a & 0x7FF] = src[i * 4];
                tmem[(a + 1) & 0x7FF] = src[i * 4 + 1];
                tmem[0x800 | (a & 0x7FF)] = src[i * 4 + 2];
                tmem[0x800 | ((a + 1) & 0x7FF)] = src[i * 4 + 3];
            }
            continue;
        }
        for (i = 0; i < rowbytes; i++) {
            u32 a = ti->tmem * 8 + row * ti->line * 8 + i;
            if (row & 1) a ^= 4;
            tmem[a & 0xFFF] = src[i];
        }
    }
}

static void load_tlut_(int t, u32 uls, u32 ult, u32 lrs)
{
    Tile *ti = &st.tile[t];
    u32 n = lrs >= uls ? ((lrs - uls) >> 2) + 1 : 0, i;
    /* the source address uses the texture image's own pixel size and width
     * (GE loads palettes through an 8-bit, width-1 image right after the
     * texels); each entry read is 16 bits */
    const u8 *src = n64ptr(st.timg) + ((((ult >> 2) * st.timg_w + (uls >> 2)) << st.timg_siz) >> 1);
    u32 base = ti->tmem * 8;
    if (n > 256) n = 256; /* TMEM holds at most 256 palette entries */
    for (i = 0; i < n; i++) {
        u32 a = (base + i * 8) & 0xFFF;
        int k;
        for (k = 0; k < 4; k++) {
            tmem[(a + k * 2) & 0xFFF] = src[i * 2];
            tmem[(a + k * 2 + 1) & 0xFFF] = src[i * 2 + 1];
        }
    }
}

/* RGBA8 from one texel of a tile; x,y already wrapped into the tile */
static inline u32 c5551(u16 c)
{
    u32 r = (c >> 11) & 31, g = (c >> 6) & 31, b = (c >> 1) & 31;
    return ((r << 3 | r >> 2) << 24) | ((g << 3 | g >> 2) << 16) | ((b << 3 | b >> 2) << 8) | ((c & 1) ? 0xFF : 0);
}
static inline u32 cia16(u16 c) { u32 i = c >> 8, a = c & 0xFF; return i << 24 | i << 16 | i << 8 | a; }

static u32 texel(const Tile *ti, u32 x, u32 y, int tlut_ia)
{
    u32 a = ti->tmem * 8 + y * ti->line * 8;
    u32 odd = (y & 1) ? 4 : 0;
    switch (ti->siz) {
    case SIZ_4: {
        u32 b = tmem[((a + (x >> 1)) ^ odd) & 0xFFF];
        u32 n = (x & 1) ? (b & 15) : (b >> 4);
        if (ti->fmt == FMT_CI && (st.om_h & 0x8000)) {
            u16 c = tmem16(0x800 + (((ti->palette << 4) | n) & 0xFF) * 8);
            return tlut_ia ? cia16(c) : c5551(c);
        }
        if (ti->fmt == FMT_IA) {
            u32 i = (n >> 1) * 255 / 7;
            return i << 24 | i << 16 | i << 8 | ((n & 1) ? 0xFF : 0);
        }
        n |= n << 4;
        return n << 24 | n << 16 | n << 8 | n;
    }
    case SIZ_8: {
        u32 b = tmem[((a + x) ^ odd) & 0xFFF];
        if (ti->fmt == FMT_CI && (st.om_h & 0x8000)) {
            u16 c = tmem16(0x800 + b * 8);
            return tlut_ia ? cia16(c) : c5551(c);
        }
        if (ti->fmt == FMT_IA) {
            u32 i = (b >> 4) * 17, al = (b & 15) * 17;
            return i << 24 | i << 16 | i << 8 | al;
        }
        return b << 24 | b << 16 | b << 8 | b;
    }
    case SIZ_16: {
        u32 o = ((a + x * 2) ^ odd) & 0xFFF;
        u16 c = (u16)(tmem[o] << 8 | tmem[o + 1]);
        if (st.om_h & 0x8000) {
            /* TLUT on with a 16-bit tile: the RDP indexes the palette with the
             * texel's upper byte (GE's water: CI8 data read as RGBA16) */
            u16 pc = tmem16(0x800 + (c >> 8) * 8);
            return tlut_ia ? cia16(pc) : c5551(pc);
        }
        if (ti->fmt == FMT_IA) return cia16(c);
        return c5551(c);
    }
    default: { /* 32-bit */
        u32 o = ((a + x * 2) ^ odd) & 0x7FF;
        return (u32)tmem[o] << 24 | (u32)tmem[o + 1] << 16 | (u32)tmem[0x800 | o] << 8 | tmem[0x800 | (o + 1)];
    }
    }
}

/* texture cache: decoded RGBA8 GX textures in a MEM2 arena */
#define TC_SLOTS 8192
#define TC_ARENA (8 * 1024 * 1024)
typedef struct {
    u64 key;
    GXTexObj obj;
    u16 w, h;
    u8 used;
} TexEntry;
static TexEntry tcache[TC_SLOTS];
static int tc_count;
static u8 *tc_arena;
static u32 tc_pos;
static int tc_new_data;

/* last bind per texmap (see bind_tile) */
typedef struct { u64 key; u32 gen; u32 mode; Tile tile; TexXf xf; int valid; } BindMemo;
static BindMemo bind_memo[2];

static u32 tc_resets;
u32 n64gfx_tc_resets(void) { return tc_resets; }
static void tc_reset(void)
{
    tc_resets++;
    bind_memo[0].valid = bind_memo[1].valid = 0;
    GX_DrawDone(); /* the GPU may still read old textures */
    memset(tcache, 0, sizeof(tcache));
    tc_count = 0;
    tc_pos = 0;
    GX_InvalidateTexAll();
}


static u32 tex_w_of(const Tile *ti, int *wrap_s)
{
    u32 w = ((ti->lrs - ti->uls) >> 2) + 1;
    *wrap_s = 0;
    if (ti->masks && !(ti->cms & 2)) {
        w = 1u << ti->masks;
        *wrap_s = (ti->cms & 1) ? 2 : 1;
    }
    if (w > 1024) w = 1024;
    if (w == 0) w = 1;
    return w;
}
/* RDP: with clamp on, the coordinate is clamped to the tile first and the
 * mask (wrap or mirror) still applies inside it */
static inline u32 mask_coord(u32 x, u32 mask, u32 cm)
{
    u32 m;
    if (!mask || !(cm & 2)) return x;
    m = 1u << mask;
    if ((cm & 1) && (x & m)) return (m - 1) - (x & (m - 1));
    return x & (m - 1);
}

static u32 tex_h_of(const Tile *ti, int *wrap_t)
{
    u32 h = ((ti->lrt - ti->ult) >> 2) + 1;
    *wrap_t = 0;
    if (ti->maskt && !(ti->cmt & 2)) {
        h = 1u << ti->maskt;
        *wrap_t = (ti->cmt & 1) ? 2 : 1;
    }
    if (h > 1024) h = 1024;
    if (h == 0) h = 1;
    return h;
}

static u32 decode_buf[1024 * 64];
int n64gfx_texlog;
int n64gfx_hd_audit;


static unsigned replacement_id(const Tile *ti, u32 w, u32 h)
{
    unsigned id = tmem_texture[ti->tmem];
    u32 span, i;
    if (!texture_pack_find(id, w, h)) return 0;
    span = ti->line * h;
    if (ti->siz == SIZ_32) span /= 2;
    if (!span || span > 512) return 0;
    for (i = 1; i < span; ++i)
        if (tmem_texture[(ti->tmem + i) & 511] != id) return 0;
    if (ti->siz == SIZ_32)
        for (i = 0; i < span; ++i)
            if (tmem_texture[256 + ((ti->tmem + i) & 255)] != id) return 0;
    return id;
}

static u64 tex_key(const Tile *ti, u32 w, u32 h, int tlut_ia)
{
    int tlut16 = ti->siz == SIZ_16 && (st.om_h & 0x8000);
    u64 key = 0xCBF29CE484222325ULL;
    u32 span, start = ti->tmem * 8;
    key ^= (u64)(ti->fmt | ti->siz << 3 | ti->palette << 5 | ti->cmt << 9 | ti->cms << 11 | ti->maskt << 13 |
                 ti->masks << 17 | ti->shiftt << 21 | ti->shifts << 25 | (u32)tlut_ia << 29 | (u32)tlut16 << 30 | (u32)((st.om_h >> 15) & 1) << 31);
    key = (key ^ ((u64)ti->line << 32 | ti->tmem)) * 0x100000001B3ULL;
    key = (key ^ ((u64)(ti->uls | (u32)ti->ult << 16) << 32 | (ti->lrs | (u32)ti->lrt << 16))) * 0x100000001B3ULL;
    key ^= (u64)w << 48 ^ (u64)h << 36;
    span = ti->line * 8 * h;
    if (ti->siz == SIZ_32) span /= 2;
    if (span == 0 || span > 4096) span = 4096;
    key = tmem_key(key, start, span);
    if (ti->siz == SIZ_32) key = tmem_key(key, 0x800 + (start & 0x7FF), span > 0x800 ? 0x800 : span);
    if (tlut16) key = tmem_key(key, 0x800, 2048);
    if (ti->fmt == FMT_CI && (st.om_h & 0x8000)) {
        if (ti->siz == SIZ_4) key = tmem_key(key, 0x800 + ti->palette * 128, 128);
        else key = tmem_key(key, 0x800, 2048);
    }
    return key ^ ((u64)replacement_id(ti, w, h) * 0x9E3779B97F4A7C15ULL);
}

/* last bind per texmap: same texture and filter -> the GX texture object is
 * still loaded and the coordinate transform is unchanged */

static void bind_tile_(int t, int map, TexXf *xf, u64 key);
static void bind_tile(int t, int map, TexXf *xf)
{
    BindMemo *m = &bind_memo[map == GX_TEXMAP0 ? 0 : 1];
    Tile *ti = &st.tile[t & 7];
    u32 mode = st.om_h & 0x3FF000; /* cycle type, texture filter, TLUT type */
    int ws, wt;
    u64 key, t0 = gettime();
    if (m->valid && m->gen == tmem_gen && m->mode == mode && memcmp(&m->tile, ti, sizeof(Tile)) == 0) {
        *xf = m->xf;
        n64gfx_stats.tex_hits++;
        n64gfx_stats.bind_ticks += gettime() - t0;
        return;
    }
    key = tex_key(ti, tex_w_of(ti, &ws), tex_h_of(ti, &wt), ((st.om_h >> 14) & 3) == 3);
    if (m->valid && m->key == key && m->mode == mode && memcmp(&m->tile, ti, sizeof(Tile)) == 0) {
        *xf = m->xf;
        m->gen = tmem_gen;
        n64gfx_stats.tex_hits++;
        n64gfx_stats.bind_ticks += gettime() - t0;
        return;
    }
    bind_tile_(t, map, xf, key);
    m->key = key;
    m->tile = *ti;
    m->gen = tmem_gen;
    m->mode = mode;
    m->xf = *xf;
    m->valid = xf->valid;
}

/* after a TMEM load: only start a new batch if a texture in use changed */
static int tex_check;
static void tex_recheck(void)
{
    int m;
    tex_check = 0;
    if (state_dirty) return;
    for (m = 0; m < 2; m++) {
        BindMemo *b = &bind_memo[m];
        Tile *ti = &st.tile[(st.tex_tile + m) & 7];
        int ws, wt;
        if (!texxf[m].valid) continue;
        if (!b->valid || memcmp(&b->tile, ti, sizeof(Tile))) { flush(); state_dirty = 1; return; }
        if (b->gen == tmem_gen) continue;
        if (tex_key(ti, tex_w_of(ti, &ws), tex_h_of(ti, &wt), ((st.om_h >> 14) & 3) == 3) != b->key) {
            flush();
            state_dirty = 1;
            return;
        }
        b->gen = tmem_gen;
    }
}

/* ---- native GX texture formats: the N64 format decides the GX one, so
 * textures take 1/8..1/2 of the RGBA8 size in MEM2 and in the texture cache */
static u8 gx_fmt_for(const Tile *ti, int tlut_ia)
{
    if (ti->siz == SIZ_16 && (st.om_h & 0x8000)) return tlut_ia ? GX_TF_IA8 : GX_TF_RGB5A3; /* TLUT on 16-bit */
    switch (ti->fmt) {
    case FMT_I:    return ti->siz == SIZ_4 ? GX_TF_I4 : GX_TF_I8;
    case FMT_IA:   return ti->siz == SIZ_16 ? GX_TF_IA8 : GX_TF_IA4;
    case FMT_CI:
        if (!(st.om_h & 0x8000)) return ti->siz == SIZ_4 ? GX_TF_I4 : GX_TF_I8; /* TLUT off: read as I (D161) */
        return tlut_ia ? GX_TF_IA8 : GX_TF_RGB5A3;
    case FMT_RGBA: return ti->siz == SIZ_32 ? GX_TF_RGBA8 : GX_TF_RGB5A3;
    default:       return GX_TF_RGBA8;
    }
}
static void gx_blk(u8 f, u32 *bw, u32 *bh, u32 *bpp4) /* block size, bits per texel / 4 */
{
    switch (f) {
    case GX_TF_I4:  *bw = 8; *bh = 8; *bpp4 = 1; break;
    case GX_TF_I8: case GX_TF_IA4: *bw = 8; *bh = 4; *bpp4 = 2; break;
    case GX_TF_IA8: case GX_TF_RGB5A3: *bw = 4; *bh = 4; *bpp4 = 4; break;
    default: *bw = 4; *bh = 4; *bpp4 = 8; break;
    }
}
static inline u16 rgb5a3(u32 c)
{
    u32 r = c >> 24, g = (c >> 16) & 0xFF, b = (c >> 8) & 0xFF, a = c & 0xFF;
    if (a >= 0xE0) return 0x8000 | (r >> 3) << 10 | (g >> 3) << 5 | (b >> 3);
    return (a >> 5) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | (b >> 4);
}
/* decode_buf (linear RGBA8, pw x ph) -> GX tiled format */
static void gx_encode(u8 f, u8 *dst, u32 pw, u32 ph)
{
    u32 x, y, bw, bh, bpp4, i, j;
    u8 *o = dst;
    gx_blk(f, &bw, &bh, &bpp4);
    for (y = 0; y < ph; y += bh)
        for (x = 0; x < pw; x += bw) {
            if (f == GX_TF_RGBA8) {
                for (i = 0; i < 16; i++) {
                    u32 c = decode_buf[(y + i / 4) * pw + x + (i & 3)];
                    o[i * 2] = c & 0xFF; o[i * 2 + 1] = c >> 24;
                    o[32 + i * 2] = (c >> 16) & 0xFF; o[32 + i * 2 + 1] = (c >> 8) & 0xFF;
                }
                o += 64;
                continue;
            }
            for (j = 0; j < bh; j++) {
                const u32 *row = &decode_buf[(y + j) * pw + x];
                switch (f) {
                case GX_TF_I4:
                    for (i = 0; i < 8; i += 2) *o++ = (row[i] >> 24 & 0xF0) | (row[i + 1] >> 28);
                    break;
                case GX_TF_I8:
                    for (i = 0; i < 8; i++) *o++ = row[i] >> 24;
                    break;
                case GX_TF_IA4:
                    for (i = 0; i < 8; i++) *o++ = (row[i] & 0xF0) | (row[i] >> 28);
                    break;
                case GX_TF_IA8:
                    for (i = 0; i < 4; i++) { *o++ = row[i] & 0xFF; *o++ = row[i] >> 24; }
                    break;
                default: /* RGB5A3 */
                    for (i = 0; i < 4; i++) { u16 v = rgb5a3(row[i]); *o++ = v >> 8; *o++ = v & 0xFF; }
                    break;
                }
            }
        }
}

/* fast path: CI4/CI8 through the TLUT straight into GX RGB5A3 or IA8 tiles
 * (the bulk of GE's textures); same addressing as texel() */
static int decode_ci_fast(const Tile *ti, u32 w, u32 h, int ws, int wt, u32 pw, u32 ph, int tlut_ia, u8 gfmt, u8 *dst)
{
    static u16 pal[256];
    static u16 sxm[1024];
    u32 i, x, y, bx, by;
    u8 *o = dst;
    if (ti->fmt != FMT_CI || !(st.om_h & 0x8000) || (ti->siz != SIZ_4 && ti->siz != SIZ_8)) return 0;
    if (gfmt != (tlut_ia ? GX_TF_IA8 : GX_TF_RGB5A3) || pw > 1024) return 0;
    for (i = 0; i < 256; i++) {
        u16 c = tmem16(0x800 + i * 8);
        if (tlut_ia) pal[i] = (u16)((c & 0xFF) << 8 | (c >> 8)); /* IA8 tile bytes: A, I */
        else pal[i] = rgb5a3(c5551(c));
    }
    for (x = 0; x < pw; x++) sxm[x] = mask_coord(x < w ? x : (ws ? x % w : w - 1), ti->masks, ti->cms);
    for (by = 0; by < ph; by += 4)
        for (bx = 0; bx < pw; bx += 4)
            for (y = by; y < by + 4; y++) {
                u32 sy = mask_coord(y < h ? y : (wt ? y % h : h - 1), ti->maskt, ti->cmt);
                u32 a = ti->tmem * 8 + sy * ti->line * 8, odd = (sy & 1) ? 4 : 0;
                for (x = bx; x < bx + 4; x++) {
                    u32 sx = sxm[x], idx;
                    if (ti->siz == SIZ_8) idx = tmem[((a + sx) ^ odd) & 0xFFF];
                    else {
                        u32 b = tmem[((a + (sx >> 1)) ^ odd) & 0xFFF];
                        idx = ((ti->palette << 4) | ((sx & 1) ? (b & 15) : (b >> 4))) & 0xFF;
                    }
                    *o++ = pal[idx] >> 8;
                    *o++ = pal[idx] & 0xFF;
                }
            }
    return 1;
}

static void bind_tile_(int t, int map, TexXf *xf, u64 key)
{
    Tile *ti = &st.tile[t & 7];
    int ws, wt, tlut_ia = ((st.om_h >> 14) & 3) == 3;
    u32 w = tex_w_of(ti, &ws), h = tex_h_of(ti, &wt);
    u8 gfmt = gx_fmt_for(ti, tlut_ia);
    u32 bw, bh, bpp4, pw, ph;
    u32 slot, i;
    TexEntry *e;
    int bilerp = ((st.om_h >> 12) & 3) != 0 && ((st.om_h >> 20) & 3) != 2;
    u64 t_bind = gettime(), t_dec = 0;
    unsigned hd_id = replacement_id(ti, w, h);
    const WiiTexture *hd = texture_pack_find(hd_id, w, h);
    unsigned source_id = tmem_texture[ti->tmem];
    int mark_missing = n64gfx_hd_audit && source_id && !hd;
    GXTexObj hd_obj, *obj;
    u32 coord_w = w, coord_h = h;

    if (hd) {
        GX_InitTexObj(&hd_obj, (void *)hd->pixels, hd->width, hd->height, hd->format,
                      ws == 2 ? GX_MIRROR : ws ? GX_REPEAT : GX_CLAMP,
                      wt == 2 ? GX_MIRROR : wt ? GX_REPEAT : GX_CLAMP, GX_FALSE);
        obj = &hd_obj;
        texture_pack_used(hd_id);
        goto bind;
    }

    if (mark_missing) {
        gfmt = GX_TF_RGBA8;
        key ^= 0xDDE4959A0662AC4BULL;
        texture_pack_missing(source_id, w, h);
    }
    gx_blk(gfmt, &bw, &bh, &bpp4);
    pw = (w + bw - 1) & ~(bw - 1);
    ph = (h + bh - 1) & ~(bh - 1);
    slot = (u32)(key ^ (key >> 29)) & (TC_SLOTS - 1);
    for (i = 0; i < TC_SLOTS; i++) {
        e = &tcache[(slot + i) & (TC_SLOTS - 1)];
        if (!e->used || e->key == key) break;
    }
    if (!e->used) {
        u32 x, y, bytes = pw * ph * bpp4 / 2;
        u8 *dst;
        t_dec = gettime();
        if (tc_count > TC_SLOTS * 3 / 4 || tc_pos + bytes > TC_ARENA || pw * ph > sizeof(decode_buf) / 4) {
            if (pw * ph > sizeof(decode_buf) / 4) { xf->valid = 0; return; }
            tc_reset();
            bind_tile_(t, map, xf, key);
            return;
        }
        tmem_materialize(); /* bring the emulated TMEM up to date for decoding */
        dst = tc_arena + tc_pos;
        if (!mark_missing && !n64gfx_texlog && decode_ci_fast(ti, w, h, ws, wt, pw, ph, tlut_ia, gfmt, dst)) goto encoded;
        /* decode to linear RGBA8, padding by wrap or clamp */
        for (y = 0; y < ph; y++) {
            u32 sy = mask_coord(y < h ? y : (wt ? y % h : h - 1), ti->maskt, ti->cmt);
            for (x = 0; x < pw; x++) {
                u32 sx = mask_coord(x < w ? x : (ws ? x % w : w - 1), ti->masks, ti->cms);
                u32 color = texel(ti, sx, sy, tlut_ia);
                if (mark_missing)
                    color = (((x ^ y) & 4) ? 0xFF00FF00u : 0x20202000u) | (color & 255);
                decode_buf[y * pw + x] = color;
            }
        }
        {
            /* debug: texture inventory (fmt, palette, average colour) */
            static int nlog;
            if (n64gfx_texlog && nlog < 400) {
                u32 k, n = w * h, ar = 0, ag = 0, ab = 0;
                for (k = 0; k < pw * ph; k += 1 + pw * ph / 256) { u32 c = decode_buf[k]; ar += c >> 24; ag += (c >> 16) & 255; ab += (c >> 8) & 255; }
                k = (pw * ph + (1 + pw * ph / 256) - 1) / (1 + pw * ph / 256);
                nlog++;
                log_printf("tex: fmt %d siz %d pal %d tlut %d tmem %03x line %d %ux%u mask %d/%d cyc %d avg %02x%02x%02x n %u\n", ti->fmt, ti->siz, ti->palette,
                           (int)((st.om_h >> 14) & 3), ti->tmem, ti->line, w, h, ti->masks, ti->maskt, (int)((st.om_h >> 20) & 3),
                           ar / k, ag / k, ab / k, n);
            }
        }
        gx_encode(gfmt, dst, pw, ph);
encoded:
        DCFlushRange(dst, bytes);
        e->used = 1;
        e->key = key;
        e->w = pw;
        e->h = ph;
        GX_InitTexObj(&e->obj, dst, pw, ph, gfmt,
                      ws == 2 ? GX_MIRROR : ws ? GX_REPEAT : GX_CLAMP,
                      wt == 2 ? GX_MIRROR : wt ? GX_REPEAT : GX_CLAMP, GX_FALSE);
        tc_pos += (bytes + 31) & ~31u;
        tc_count++;
        tc_new_data = 1;
        n64gfx_stats.tex_decodes++;
        n64gfx_stats.decode_ticks += gettime() - t_dec;
    } else {
        n64gfx_stats.tex_hits++;
    }
    obj = &e->obj;
    coord_w = e->w;
    coord_h = e->h;
bind:
    GX_InitTexObjFilterMode(obj, bilerp ? GX_LINEAR : GX_NEAR, bilerp ? GX_LINEAR : GX_NEAR);
    GX_LoadTexObj(obj, map);
    n64gfx_stats.bind_ticks += gettime() - t_bind;

    xf->valid = 1;
    xf->scale_u = 1.0f / (float)coord_w;
    xf->scale_v = 1.0f / (float)coord_h;
    xf->off_u = ti->uls / 4.0f - (bilerp ? 0.5f : 0.0f);
    xf->off_v = ti->ult / 4.0f - (bilerp ? 0.5f : 0.0f);
    xf->shf_s = ti->shifts == 0 ? 1.0f : ti->shifts <= 10 ? 1.0f / (1 << ti->shifts) : (float)(1 << (16 - ti->shifts));
    xf->shf_t = ti->shiftt == 0 ? 1.0f : ti->shiftt <= 10 ? 1.0f / (1 << ti->shiftt) : (float)(1 << (16 - ti->shiftt));
}

/* ======================================================= GX SHADOW
 * Only write GX registers that actually change (TEV stages, constants,
 * pixel-engine modes, projection, viewport). gxs_reset() after any code that
 * programs GX behind this layer's back. */
typedef struct {
    u8 order[3], cin[4], ain[4], cop[5], aop[5], ksel[2], valid;
} StageSh;
static struct {
    StageSh st[16];
    int nstages;
    u32 tevreg0, kc0, kc1, kc3;
    u32 blend, acmp, zmode, scis[4];
    int colorupd, zcomploc;
    u32 fogkey, cull;
    float proj[4][4]; int projtype;
    float vp[4];
    int valid;
} gxs;

static void gxs_reset(void) { memset(&gxs, 0, sizeof(gxs)); }

static void sh_tev_stage(int s, u8 coord, u8 map, u8 ca, u8 cb, u8 cc, u8 cd, u8 aa, u8 ab, u8 ac, u8 ad,
                         u8 cop, u8 cclamp, u8 creg, u8 aop, u8 aclamp, u8 areg, u8 kc, u8 ka)
{
    StageSh *h = &gxs.st[s];
    if (!h->valid || h->order[0] != coord || h->order[1] != map) {
        GX_SetTevOrder(s, coord, map, GX_COLOR0A0);
        h->order[0] = coord; h->order[1] = map;
    }
    if (!h->valid || h->cin[0] != ca || h->cin[1] != cb || h->cin[2] != cc || h->cin[3] != cd) {
        GX_SetTevColorIn(s, ca, cb, cc, cd);
        h->cin[0] = ca; h->cin[1] = cb; h->cin[2] = cc; h->cin[3] = cd;
    }
    if (!h->valid || h->ain[0] != aa || h->ain[1] != ab || h->ain[2] != ac || h->ain[3] != ad) {
        GX_SetTevAlphaIn(s, aa, ab, ac, ad);
        h->ain[0] = aa; h->ain[1] = ab; h->ain[2] = ac; h->ain[3] = ad;
    }
    if (!h->valid || h->cop[0] != cop || h->cop[1] != cclamp || h->cop[2] != creg) {
        GX_SetTevColorOp(s, cop, GX_TB_ZERO, GX_CS_SCALE_1, cclamp, creg);
        h->cop[0] = cop; h->cop[1] = cclamp; h->cop[2] = creg;
    }
    if (!h->valid || h->aop[0] != aop || h->aop[1] != aclamp || h->aop[2] != areg) {
        GX_SetTevAlphaOp(s, aop, GX_TB_ZERO, GX_CS_SCALE_1, aclamp, areg);
        h->aop[0] = aop; h->aop[1] = aclamp; h->aop[2] = areg;
    }
    if (!h->valid || h->ksel[0] != kc) { GX_SetTevKColorSel(s, kc); h->ksel[0] = kc; }
    if (!h->valid || h->ksel[1] != ka) { GX_SetTevKAlphaSel(s, ka); h->ksel[1] = ka; }
    if (!h->valid) GX_SetTevSwapMode(s, GX_TEV_SWAP0, GX_TEV_SWAP0);
    h->valid = 1;
}

static inline u32 gxc(GXColor c) { return (u32)c.r << 24 | (u32)c.g << 16 | (u32)c.b << 8 | c.a; }
static void sh_tevcolor0(GXColor c) { if (!gxs.valid || gxs.tevreg0 != gxc(c)) { GX_SetTevColor(GX_TEVREG0, c); gxs.tevreg0 = gxc(c); } }
static void sh_kcolor(int i, GXColor c)
{
    u32 *sv = i == GX_KCOLOR0 ? &gxs.kc0 : i == GX_KCOLOR1 ? &gxs.kc1 : &gxs.kc3;
    if (!gxs.valid || *sv != gxc(c)) { GX_SetTevKColor(i, c); *sv = gxc(c); }
}
static void sh_blend(u8 t, u8 sf, u8 df)
{
    u32 k = t << 16 | sf << 8 | df;
    if (!gxs.valid || gxs.blend != k) { GX_SetBlendMode(t, sf, df, GX_LO_CLEAR); gxs.blend = k; }
}
static void sh_acmp(u8 c0, u8 r0)
{
    u32 k = c0 << 8 | r0;
    if (!gxs.valid || gxs.acmp != k) { GX_SetAlphaCompare(c0, r0, GX_AOP_AND, GX_ALWAYS, 0); gxs.acmp = k; }
}
static void sh_zmode(u8 en, u8 fn, u8 upd)
{
    u32 k = en << 16 | fn << 8 | upd;
    if (!gxs.valid || gxs.zmode != k) { GX_SetZMode(en, fn, upd); gxs.zmode = k; }
}
static void sh_scissor(u32 x, u32 y, u32 w, u32 h)
{
    if (!gxs.valid || gxs.scis[0] != x || gxs.scis[1] != y || gxs.scis[2] != w || gxs.scis[3] != h) {
        GX_SetScissor(x, y, w, h);
        gxs.scis[0] = x; gxs.scis[1] = y; gxs.scis[2] = w; gxs.scis[3] = h;
    }
}
static void sh_proj(float m[4][4], int type)
{
    if (!gxs.valid || gxs.projtype != type || memcmp(gxs.proj, m, sizeof(gxs.proj))) {
        GX_LoadProjectionMtx(m, type);
        memcpy(gxs.proj, m, sizeof(gxs.proj));
        gxs.projtype = type;
    }
}
static void sh_viewport(float x, float y, float w, float h)
{
    if (!gxs.valid || gxs.vp[0] != x || gxs.vp[1] != y || gxs.vp[2] != w || gxs.vp[3] != h) {
        GX_SetViewport(x, y, w, h, 0.0f, 1.0f);
        gxs.vp[0] = x; gxs.vp[1] = y; gxs.vp[2] = w; gxs.vp[3] = h;
    }
}
/* N64 fog = (z_ndc * fm + fo) / 255 with z_ndc = 2 * z_screen - 1: linear in
 * screen depth, which is exactly GX's orthographic linear fog */
static void sh_fog(int on)
{
    float fm = st.fog_m, fo = st.fog_o, z0, z1;
    u32 k;
    if (!on) {
        if (!gxs.valid || gxs.fogkey != 0) { GX_SetFog(GX_FOG_NONE, 0, 1, 0, 1, (GXColor){0, 0, 0, 0}); gxs.fogkey = 0; }
        return;
    }
    k = (u32)(u16)st.fog_m << 16 ^ (u16)st.fog_o ^ *(u32 *)st.fogc * 31u ^ 0x80000000u;
    if (gxs.valid && gxs.fogkey == k) return;
    z0 = (fm - fo) / (2.0f * fm);
    z1 = (255.0f + fm - fo) / (2.0f * fm);
    GX_SetFog(GX_FOG_ORTHO_LIN, z0, z1, 0.0f, 1.0f, (GXColor){st.fogc[0], st.fogc[1], st.fogc[2], 255});
    gxs.fogkey = k;
}
static void sh_cull(u32 c)
{
    u8 m = c == 0x3000 ? GX_CULL_ALL : c == 0x2000 ? GX_CULL_FRONT : c == 0x1000 ? GX_CULL_BACK : GX_CULL_NONE; /* GX front = CW on screen */
    if (!gxs.valid || gxs.cull != m + 1) { GX_SetCullMode(m); gxs.cull = m + 1; }
}
static void sh_misc(void)
{
    if (!gxs.valid || !gxs.colorupd) { GX_SetColorUpdate(GX_TRUE); gxs.colorupd = 1; }
    if (!gxs.valid || !gxs.zcomploc) { GX_SetZCompLoc(GX_FALSE); gxs.zcomploc = 1; }
}

/* ============================================================== TEV */

/* N64 combiner source ids */
enum { CC_COMBINED, CC_TEXEL0, CC_TEXEL1, CC_PRIM, CC_SHADE, CC_ENV, CC_ONE, CC_ZERO,
       CC_COMBINED_A, CC_TEXEL0_A, CC_TEXEL1_A, CC_PRIM_A, CC_SHADE_A, CC_ENV_A, CC_PRIM_LOD, CC_FOG };

static int cc_a(u32 v) { static const s8 m[16] = {0,1,2,3,4,5,6,7, 7,7,7,7,7,7,7,7}; return v == 7 ? CC_ZERO : m[v & 15]; }
static int cc_b(u32 v) { if (v >= 6) return CC_ZERO; return (int)v; }
static int cc_c(u32 v)
{
    switch (v) {
    case 0: return CC_COMBINED; case 1: return CC_TEXEL0; case 2: return CC_TEXEL1;
    case 3: return CC_PRIM; case 4: return CC_SHADE; case 5: return CC_ENV;
    case 7: return CC_COMBINED_A; case 8: return CC_TEXEL0_A; case 9: return CC_TEXEL1_A;
    case 10: return CC_PRIM_A; case 11: return CC_SHADE_A; case 12: return CC_ENV_A;
    case 14: return CC_PRIM_LOD;
    default: return CC_ZERO;
    }
}
static int cc_d(u32 v) { return v == 6 ? CC_ONE : v == 7 ? CC_ZERO : (int)v; }
/* alpha: A,B,D: 0 comb 1 t0 2 t1 3 prim 4 shade 5 env 6 one 7 zero; C: 0 lod 6 primlod */
static int ac_abd(u32 v) { return v == 6 ? CC_ONE : v == 7 ? CC_ZERO : (int)v; }
static int ac_c(u32 v) { return v == 0 ? CC_ZERO : v == 6 ? CC_PRIM_LOD : v == 7 ? CC_ZERO : (int)v; }

typedef struct { u8 kc, ka; } KSel; /* chosen konst selectors for a stage (0xFF = none) */

static u8 tev_c(int src, KSel *k)
{
    switch (src) {
    case CC_COMBINED: return GX_CC_CPREV;
    case CC_TEXEL0: return GX_CC_C1;
    case CC_TEXEL1: return GX_CC_C2;
    case CC_PRIM: if (k->kc == 0xFF || k->kc == GX_TEV_KCSEL_K0) { k->kc = GX_TEV_KCSEL_K0; return GX_CC_KONST; } return GX_CC_ONE;
    case CC_SHADE: return GX_CC_RASC;
    case CC_ENV: return GX_CC_C0;
    case CC_ONE: return GX_CC_ONE;
    case CC_COMBINED_A: return GX_CC_APREV;
    case CC_TEXEL0_A: return GX_CC_A1;
    case CC_TEXEL1_A: return GX_CC_A2;
    case CC_PRIM_A: if (k->kc == 0xFF || k->kc == GX_TEV_KCSEL_K0_A) { k->kc = GX_TEV_KCSEL_K0_A; return GX_CC_KONST; } return GX_CC_ONE;
    case CC_SHADE_A: return GX_CC_RASA;
    case CC_ENV_A: return GX_CC_A0;
    case CC_PRIM_LOD: if (k->kc == 0xFF || k->kc == GX_TEV_KCSEL_K1_A) { k->kc = GX_TEV_KCSEL_K1_A; return GX_CC_KONST; } return GX_CC_ONE;
    case CC_FOG: if (k->kc == 0xFF || k->kc == GX_TEV_KCSEL_K3) { k->kc = GX_TEV_KCSEL_K3; return GX_CC_KONST; } return GX_CC_ZERO;
    default: return GX_CC_ZERO;
    }
}

static u8 tev_a(int src, KSel *k)
{
    switch (src) {
    case CC_COMBINED: return GX_CA_APREV;
    case CC_TEXEL0: return GX_CA_A1;
    case CC_TEXEL1: return GX_CA_A2;
    case CC_PRIM: if (k->ka == 0xFF || k->ka == GX_TEV_KASEL_K0_A) { k->ka = GX_TEV_KASEL_K0_A; return GX_CA_KONST; } return GX_CA_ZERO;
    case CC_SHADE: return GX_CA_RASA;
    case CC_ENV: return GX_CA_A0;
    case CC_ONE: if (k->ka == 0xFF || k->ka == GX_TEV_KASEL_1) { k->ka = GX_TEV_KASEL_1; return GX_CA_KONST; } return GX_CA_ZERO;
    case CC_PRIM_LOD: if (k->ka == 0xFF || k->ka == GX_TEV_KASEL_K1_A) { k->ka = GX_TEV_KASEL_K1_A; return GX_CA_KONST; } return GX_CA_ZERO;
    default: return GX_CA_ZERO;
    }
}

typedef struct { int a, b, c, d; } Comb;

static int stage_n;

/* one TEV stage: out = d +/- lerp(a,b,c); color and alpha parts given as GX ids */
static void tev_stage(u8 ca, u8 cb, u8 cc, u8 cd, int csub, int cclamp, u8 creg,
                      u8 aa, u8 ab, u8 ac, u8 ad, int asub, int aclamp, u8 areg, KSel k,
                      u8 texmap, u8 texcoord)
{
    int s = stage_n++;
    sh_tev_stage(s, texcoord, texmap, ca, cb, cc, cd, aa, ab, ac, ad, csub ? GX_TEV_SUB : GX_TEV_ADD, cclamp, creg,
                 asub ? GX_TEV_SUB : GX_TEV_ADD, aclamp, areg, k.kc == 0xFF ? GX_TEV_KCSEL_1 : k.kc,
                 k.ka == 0xFF ? GX_TEV_KASEL_1 : k.ka);
}

/* emit one N64 cycle: (A-B)*C+D for colour and alpha into PREV */
static void emit_cycle(const Comb *c, const Comb *al)
{
    KSel k1 = {0xFF, 0xFF}, k2 = {0xFF, 0xFF};
    /* colour: lerp form  d + a + c*(b - a)  with a=B, b=A  gives (A-B)*C + D + B */
    int c_two = c->b != CC_ZERO && c->d != c->b && !(c->c == CC_ZERO);
    int a_two = al->b != CC_ZERO && al->d != al->b && !(al->c == CC_ZERO);
    u8 ca, cb, cc, cd, aa, ab, ac, ad;
    int cpass = 0, apass = 0;

    if (c->c == CC_ZERO || c->a == c->b) { ca = GX_CC_ZERO; cb = GX_CC_ZERO; cc = GX_CC_ZERO; cd = tev_c(c->d, &k1); cpass = 1; }
    else if (c->b == CC_ZERO) { ca = GX_CC_ZERO; cb = tev_c(c->a, &k1); cc = tev_c(c->c, &k1); cd = tev_c(c->d, &k1); }
    else if (c->d == c->b) { ca = tev_c(c->b, &k1); cb = tev_c(c->a, &k1); cc = tev_c(c->c, &k1); cd = GX_CC_ZERO; }
    else { ca = tev_c(c->b, &k1); cb = tev_c(c->a, &k1); cc = tev_c(c->c, &k1); cd = tev_c(c->d, &k1); }

    if (al->c == CC_ZERO || al->a == al->b) { aa = GX_CA_ZERO; ab = GX_CA_ZERO; ac = GX_CA_ZERO; ad = tev_a(al->d, &k1); apass = 1; }
    else if (al->b == CC_ZERO) { aa = GX_CA_ZERO; ab = tev_a(al->a, &k1); ac = tev_a(al->c, &k1); ad = tev_a(al->d, &k1); }
    else if (al->d == al->b) { aa = tev_a(al->b, &k1); ab = tev_a(al->a, &k1); ac = tev_a(al->c, &k1); ad = GX_CA_ZERO; }
    else { aa = tev_a(al->b, &k1); ab = tev_a(al->a, &k1); ac = tev_a(al->c, &k1); ad = tev_a(al->d, &k1); }
    (void)cpass; (void)apass;

    if (!c_two && !a_two) {
        tev_stage(ca, cb, cc, cd, 0, GX_TRUE, GX_TEVPREV, aa, ab, ac, ad, 0, GX_TRUE, GX_TEVPREV, k1,
                  GX_TEXMAP_NULL, GX_TEXCOORDNULL);
        return;
    }
    /* two stages: stage 1 writes REG2's slot only if B reads PREV; else PREV.
     * Second stage subtracts B. */
    {
        int c_b_prev = c_two && (c->b == CC_COMBINED || c->b == CC_COMBINED_A);
        int a_b_prev = a_two && al->b == CC_COMBINED;
        u8 creg = c_b_prev ? GX_TEVREG2 : GX_TEVPREV, areg = a_b_prev ? GX_TEVREG2 : GX_TEVPREV;
        u8 c_from = creg == GX_TEVREG2 ? GX_CC_C2 : GX_CC_CPREV, a_from = areg == GX_TEVREG2 ? GX_CA_A2 : GX_CA_APREV;
        tev_stage(ca, cb, cc, cd, 0, GX_FALSE, creg, aa, ab, ac, ad, 0, GX_FALSE, areg, k1,
                  GX_TEXMAP_NULL, GX_TEXCOORDNULL);
        tev_stage(c_two ? GX_CC_ZERO : GX_CC_ZERO, c_two ? tev_c(c->b, &k2) : GX_CC_ZERO,
                  c_two ? GX_CC_ONE : GX_CC_ZERO, c_from, c_two, GX_TRUE, GX_TEVPREV,
                  GX_CA_ZERO, a_two ? tev_a(al->b, &k2) : GX_CA_ZERO,
                  GX_CA_ZERO, a_from, a_two, GX_TRUE, GX_TEVPREV, k2, GX_TEXMAP_NULL, GX_TEXCOORDNULL);
        if (a_two) {
            /* alpha c input must be "one": use KASEL_1 on the alpha konst */
            int s = stage_n - 1;
            StageSh *h = &gxs.st[s];
            u8 b = tev_a(al->b, &k2);
            if (h->ain[0] != GX_CA_ZERO || h->ain[1] != b || h->ain[2] != GX_CA_KONST || h->ain[3] != a_from) {
                GX_SetTevAlphaIn(s, GX_CA_ZERO, b, GX_CA_KONST, a_from);
                h->ain[0] = GX_CA_ZERO; h->ain[1] = b; h->ain[2] = GX_CA_KONST; h->ain[3] = a_from;
            }
            if (h->ksel[1] != GX_TEV_KASEL_1) { GX_SetTevKAlphaSel(s, GX_TEV_KASEL_1); h->ksel[1] = GX_TEV_KASEL_1; }
        }
    }
}

static int uses(const Comb *c, int src)
{
    return c->a == src || c->b == src || c->c == src || c->d == src;
}

static void apply_state_(void);
static void apply_state(void)
{
    u64 t0 = gettime();
    apply_state_();
    n64gfx_stats.state_ticks += gettime() - t0;
}
static void apply_state_(void)
{
    u32 cyc = (st.om_h >> 20) & 3;
    Comb c0, a0, c1, a1;
    int two = cyc == 1;
    int need_t0, need_t1, fog;
    u32 bl = st.om_l >> 16;
    u32 p1 = (bl >> 14) & 3, A1 = (bl >> 10) & 3, m1 = (bl >> 6) & 3, b1 = (bl >> 2) & 3;
    u32 p2 = (bl >> 12) & 3, A2 = (bl >> 8) & 3, m2 = (bl >> 4) & 3, b2 = bl & 3;
    u32 zcmp, zupd;
    GXColor col;

    state_dirty = 0;
    stage_n = 0;

    if (batch_mode == PM_SCREEN && cyc == 3) {
        /* FILL: flat fill colour comes as vertex colour */
        c0 = (Comb){CC_ZERO, CC_ZERO, CC_ZERO, CC_SHADE};
        a0 = (Comb){CC_ZERO, CC_ZERO, CC_ZERO, CC_ONE};
        two = 0;
    } else if (batch_mode == PM_SCREEN && cyc == 2) {
        /* COPY: texel straight through */
        c0 = (Comb){CC_ZERO, CC_ZERO, CC_ZERO, CC_TEXEL0};
        a0 = (Comb){CC_ZERO, CC_ZERO, CC_ZERO, CC_TEXEL0};
        two = 0;
    } else {
        u32 h = st.comb_hi, l = st.comb_lo;
        c0 = (Comb){cc_a((h >> 20) & 15), cc_b((l >> 28) & 15), cc_c((h >> 15) & 31), cc_d((l >> 15) & 7)};
        a0 = (Comb){ac_abd((h >> 12) & 7), ac_abd((l >> 12) & 7), ac_c((h >> 9) & 7), ac_abd((l >> 9) & 7)};
        c1 = (Comb){cc_a((h >> 5) & 15), cc_b((l >> 24) & 15), cc_c(h & 31), cc_d((l >> 6) & 7)};
        a1 = (Comb){ac_abd((l >> 21) & 7), ac_abd((l >> 3) & 7), ac_c((l >> 18) & 7), ac_abd(l & 7)};
    }

    need_t0 = uses(&c0, CC_TEXEL0) || uses(&c0, CC_TEXEL0_A) || uses(&a0, CC_TEXEL0) ||
              (two && (uses(&c1, CC_TEXEL0) || uses(&c1, CC_TEXEL0_A) || uses(&a1, CC_TEXEL0)));
    need_t1 = uses(&c0, CC_TEXEL1) || uses(&c0, CC_TEXEL1_A) || uses(&a0, CC_TEXEL1) ||
              (two && (uses(&c1, CC_TEXEL1) || uses(&c1, CC_TEXEL1_A) || uses(&a1, CC_TEXEL1)));

    texxf[0].valid = texxf[1].valid = 0;
    if (need_t0) {
        int t = batch_mode == PM_SCREEN ? st.tex_tile : st.tex_tile;
        bind_tile(t, GX_TEXMAP0, &texxf[0]);
        tev_stage(GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC, 0, GX_TRUE, GX_TEVREG1,
                  GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA, 0, GX_TRUE, GX_TEVREG1, (KSel){0xFF, 0xFF},
                  GX_TEXMAP0, GX_TEXCOORD0);
    }
    if (need_t1) {
        bind_tile(st.tex_tile + 1, GX_TEXMAP1, &texxf[1]);
        tev_stage(GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC, 0, GX_TRUE, GX_TEVREG2,
                  GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA, 0, GX_TRUE, GX_TEVREG2, (KSel){0xFF, 0xFF},
                  GX_TEXMAP1, GX_TEXCOORD1);
    }
    if (tc_new_data) { GX_InvalidateTexAll(); tc_new_data = 0; }

    emit_cycle(&c0, &a0);
    if (two) emit_cycle(&c1, &a1);

    /* blender cycle 1 = fog with shade alpha (G_RM_FOG_SHADE_A) */
    fog = two && p1 == 3 && A1 == 2 && m1 == 0 && b1 == 0 && batch_mode != PM_SCREEN;
    sh_fog(fog && (st.geom & 0x10000) && st.fog_m != 0);
    sh_cull(batch_mode == PM_SCREEN ? 0 : st.geom & 0x3000);
    if (!gxs.valid || gxs.nstages != stage_n) { GX_SetNumTevStages(stage_n); gxs.nstages = stage_n; }

    /* constants */
    col = (GXColor){st.env[0], st.env[1], st.env[2], st.env[3]};
    sh_tevcolor0(col);
    sh_kcolor(GX_KCOLOR0, (GXColor){st.prim[0], st.prim[1], st.prim[2], st.prim[3]});
    sh_kcolor(GX_KCOLOR1, (GXColor){0, 0, 0, st.prim_lodfrac});
    sh_kcolor(GX_KCOLOR3, (GXColor){st.fogc[0], st.fogc[1], st.fogc[2], st.fogc[3]});

    /* blending: last active blender cycle */
    {
        u32 P = two ? p2 : p1, A = two ? A2 : A1, M = two ? m2 : m1, B = two ? b2 : b1;
        int force_bl = (st.om_l & 0x4000) != 0;
        if (batch_mode == PM_SCREEN && cyc >= 2) force_bl = 0;
        if (force_bl && P == 0 && M == 1 && A == 0 && B == 0)
            sh_blend(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA);
        else if (force_bl && P == 0 && M == 1 && B == 2)
            sh_blend(GX_BM_BLEND, A == 3 ? GX_BL_ONE : GX_BL_SRCALPHA, GX_BL_ONE);
        else
            sh_blend(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO);
    }

    /* alpha compare */
    {
        u32 ac = st.om_l & 3;
        if (batch_mode == PM_SCREEN && cyc == 3) sh_acmp(GX_ALWAYS, 0);
        else if (ac == 1) sh_acmp(GX_GREATER, st.blend[3]);
        else if ((st.om_l & 0x3000) == 0x3000 && !(st.om_l & 0x4000)) sh_acmp(GX_GEQUAL, 0x80);
        else if (batch_mode == PM_SCREEN && cyc == 2 && ac) sh_acmp(GX_GEQUAL, 0x80);
        else sh_acmp(GX_ALWAYS, 0);
        /* z after alpha test (sh_misc), so cut-outs do not write depth */
    }

    /* depth */
    zcmp = (st.om_l & 0x10) != 0;
    zupd = (st.om_l & 0x20) != 0;
    if (batch_mode == PM_SCREEN && cyc >= 2) zcmp = zupd = 0;
    if (batch_mode != PM_SCREEN && !(st.geom & 1)) zcmp = 0;
    sh_zmode(zcmp || zupd ? GX_TRUE : GX_FALSE, zcmp ? GX_LEQUAL : GX_ALWAYS, zupd ? GX_TRUE : GX_FALSE);
    sh_misc();
    gxs.valid = 1;

    /* scissor */
    {
        float x0 = st.sc_ulx * efb_sx, y0 = st.sc_uly * efb_sy;
        float x1 = st.sc_lrx * efb_sx, y1 = st.sc_lry * efb_sy;
        if (x1 > g_rmode->fbWidth) x1 = g_rmode->fbWidth;
        if (y1 > g_rmode->efbHeight) y1 = g_rmode->efbHeight;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > x0 && y1 > y0) sh_scissor((u32)x0, (u32)y0, (u32)(x1 - x0), (u32)(y1 - y0));
    }
}

/* ============================================================ GEOMETRY */

static void update_mvp(void)
{
    if (!st.mvp_dirty) return;
    mtx_mul(st.mvp, st.mv[st.mvtop], st.proj);
    st.mvp_dirty = 0;
    cur_mid_ok = 0;
}

static void norm3(float v[3])
{
    float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 1e-9f) { v[0] /= l; v[1] /= l; v[2] /= l; }
}

static void update_lights(void)
{
    float (*m)[4] = st.mv[st.mvtop];
    int i, j;
    if (!st.lights_dirty) return;
    for (i = 0; i < st.numlights; i++) {
        for (j = 0; j < 3; j++)
            st.lm[i][j] = m[j][0] * st.lights[i].dir[0] + m[j][1] * st.lights[i].dir[1] + m[j][2] * st.lights[i].dir[2];
        norm3(st.lm[i]);
    }
    for (i = 0; i < 2; i++) {
        for (j = 0; j < 3; j++)
            st.lam[i][j] = m[j][0] * st.lookat[i][0] + m[j][1] * st.lookat[i][1] + m[j][2] * st.lookat[i][2];
        norm3(st.lam[i]);
    }
    st.lights_dirty = 0;
}

static void do_vtx_(u32 addr, int n, int v0);
static void do_vtx(u32 addr, int n, int v0)
{
    u64 t0 = gettime();
    do_vtx_(addr, n, v0);
    n64gfx_stats.vtx_ticks += gettime() - t0;
}
static void do_vtx_(u32 addr, int n, int v0)
{
    const u8 *p = n64ptr(seg_addr(addr));
    float (*m)[4];
    int i;
    if (st.mvp_dirty || !cur_mid_ok) {
        update_mvp();
        cur_mid = mvp_to_ring();
        cur_mid_ok = 1;
    }
    m = st.mvp;
    (void)m;
    if (st.geom & (0x20000 | 0x40000)) update_lights();
    for (i = 0; i < n && v0 + i < 64; i++, p += 16) {
        Vert *v = &st.v[v0 + i];
        v->x = *(const s16 *)p;
        v->y = *(const s16 *)(p + 2);
        v->z = *(const s16 *)(p + 4);
        v->w = 1.0f;
        v->hw = 1;
        v->mid = cur_mid;
        v->mode = st.projmode;
        v->s = *(const s16 *)(p + 8) * st.tex_sc_s;
        v->t = *(const s16 *)(p + 10) * st.tex_sc_t;
        if (st.geom & 0x20000) {
            float nx = (s8)p[12] / 128.0f, ny = (s8)p[13] / 128.0f, nz = (s8)p[14] / 128.0f;
            float r = st.lights[st.numlights].col[0], g = st.lights[st.numlights].col[1], b = st.lights[st.numlights].col[2];
            int l;
            for (l = 0; l < st.numlights; l++) {
                float d = nx * st.lm[l][0] + ny * st.lm[l][1] + nz * st.lm[l][2];
                if (d > 0) { r += d * st.lights[l].col[0]; g += d * st.lights[l].col[1]; b += d * st.lights[l].col[2]; }
            }
            v->r = r >= 1.0f ? 255 : (u8)(r * 255.0f);
            v->g = g >= 1.0f ? 255 : (u8)(g * 255.0f);
            v->b = b >= 1.0f ? 255 : (u8)(b * 255.0f);
            v->a = p[15];
            if (st.geom & 0x40000) {
                float sx = nx * st.lam[1][0] + ny * st.lam[1][1] + nz * st.lam[1][2];
                float ty = nx * st.lam[0][0] + ny * st.lam[0][1] + nz * st.lam[0][2];
                v->s = (sx + 1.0f) * 16384.0f * st.tex_sc_s;
                v->t = (ty + 1.0f) * 16384.0f * st.tex_sc_t;
            }
        } else {
            v->r = p[12]; v->g = p[13]; v->b = p[14]; v->a = p[15];
        }
        if (st.geom & 0x10000) v->a = 255; /* G_FOG: GX fogs per pixel from depth */
    }
}

static inline void emit_vert(const Vert *v, const Vert *flat, int mi)
{
    OutV *o = &outv[nout++];
    if (v->hw) { o->x = v->x; o->y = v->y; o->z = v->z; }
    else if (v->mode == PM_PERSP) { o->x = v->x; o->y = v->y; o->z = -v->w; }
    else { o->x = v->x; o->y = v->y; o->z = v->z; }
    o->mi = mi;
    o->c = (u32)flat->r << 24 | (u32)flat->g << 16 | (u32)flat->b << 8 | flat->a;
    if (texxf[0].valid) {
        o->u0 = (v->s * texxf[0].shf_s / 32.0f - texxf[0].off_u) * texxf[0].scale_u;
        o->v0 = (v->t * texxf[0].shf_t / 32.0f - texxf[0].off_v) * texxf[0].scale_v;
    } else o->u0 = o->v0 = 0;
    if (texxf[1].valid) {
        o->u1 = (v->s * texxf[1].shf_s / 32.0f - texxf[1].off_u) * texxf[1].scale_u;
        o->v1 = (v->t * texxf[1].shf_t / 32.0f - texxf[1].off_v) * texxf[1].scale_v;
    } else o->u1 = o->v1 = 0;
}

static void do_tri_(int i0, int i1, int i2);
static void do_tri(int i0, int i1, int i2)
{
    u64 t0 = gettime();
    do_tri_(i0, i1, i2);
    n64gfx_stats.tri_ticks += gettime() - t0;
}
static void do_tri_(int i0, int i1, int i2)
{
    Vert *a = &st.v[i0 & 63], *b = &st.v[i1 & 63], *c = &st.v[i2 & 63];
    int mode = a->mode, ma, mb, mc;
    u32 cull = st.geom & 0x3000;
    if (a->hw | b->hw | c->hw) goto hw; /* GX culls and clips */
    if (cull && a->w > 0 && b->w > 0 && c->w > 0) {
        float ax = a->x / a->w, ay = a->y / a->w, bx = b->x / b->w, by = b->y / b->w;
        float cx = c->x / c->w, cy = c->y / c->w;
        float area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
        if ((cull & 0x2000) && area < 0) return;
        if ((cull & 0x1000) && area > 0) return;
    }
    /* trivial reject: all outside one plane */
    if ((a->x > a->w && b->x > b->w && c->x > c->w) || (a->x < -a->w && b->x < -b->w && c->x < -c->w) ||
        (a->y > a->w && b->y > b->w && c->y > c->w) || (a->y < -a->w && b->y < -b->w && c->y < -c->w))
        return;
hw:
    if (mode != batch_mode || nout + 3 > MAXOUT) {
        flush();
        if (mode != batch_mode) state_dirty = 1;
        batch_mode = mode;
    }
    if (tex_check) tex_recheck();
    if (state_dirty) apply_state();
    ma = slot_for(a); mb = slot_for(b); mc = slot_for(c);
    if (ma < 0 || mb < 0 || mc < 0) {
        flush();
        slot_busy = 1;
        if (state_dirty) apply_state();
        ma = slot_for(a); mb = slot_for(b); mc = slot_for(c);
    }
    if (st.geom & 0x200) { /* G_SHADING_SMOOTH */
        emit_vert(a, a, ma);
        emit_vert(b, b, mb);
        emit_vert(c, c, mc);
    } else { /* flat: first vertex colour */
        emit_vert(a, a, ma);
        emit_vert(b, a, mb);
        emit_vert(c, a, mc);
    }
    n64gfx_stats.tris++;
}

/* screen-space rectangle (N64 pixels), z in [0,1] depth */
static void do_rect_(float x0, float y0, float x1, float y1, float z, u32 rgba,
                    float s0, float t0, float s1, float t1, int flip);
static void do_rect(float x0, float y0, float x1, float y1, float z, u32 rgba,
                    float s0, float t0, float s1, float t1, int flip)
{
    u64 tt = gettime();
    do_rect_(x0, y0, x1, y1, z, rgba, s0, t0, s1, t1, flip);
    n64gfx_stats.rect_ticks += gettime() - tt;
}
static void do_rect_(float x0, float y0, float x1, float y1, float z, u32 rgba,
                    float s0, float t0, float s1, float t1, int flip)
{
    OutV q[4];
    int i;
    static const int idx[6] = {0, 1, 2, 0, 2, 3};
    if (batch_mode != PM_SCREEN || nout + 6 > MAXOUT) {
        flush();
        if (batch_mode != PM_SCREEN) state_dirty = 1;
        batch_mode = PM_SCREEN;
    }
    if (tex_check) tex_recheck();
    if (state_dirty) apply_state();
    /* the RDP covers whole pixels: snap to the N64 pixel grid before scaling,
     * otherwise 1-line rects (lry = y + 0.75) leave gaps at 1.45x */
    {
        float nx0 = floorf(x0), ny0 = floorf(y0), nx1 = ceilf(x1), ny1 = ceilf(y1);
        if (texxf[0].valid && x1 > x0 && y1 > y0) {
            float ds = (s1 - s0) / (x1 - x0), dt = (t1 - t0) / (y1 - y0);
            if (flip) { ds = (s1 - s0) / (y1 - y0); dt = (t1 - t0) / (x1 - x0); }
            s1 = s0 + ds * ((flip ? ny1 : nx1) - (flip ? ny0 : nx0));
            t1 = t0 + dt * ((flip ? nx1 : ny1) - (flip ? nx0 : ny0));
        }
        x0 = nx0; y0 = ny0; x1 = nx1; y1 = ny1;
    }
    for (i = 0; i < 4; i++) {
        q[i].z = z * 0.998f - 0.999f; /* stay inside the [-1,0] clip range */
        q[i].c = rgba;
        q[i].u1 = q[i].v1 = 0;
        q[i].mi = 0;
    }
    q[0].x = x0; q[0].y = y0; q[1].x = x1; q[1].y = y0; q[2].x = x1; q[2].y = y1; q[3].x = x0; q[3].y = y1;
    if (texxf[0].valid) {
        float us0 = (s0 * texxf[0].shf_s - texxf[0].off_u) * texxf[0].scale_u;
        float us1 = (s1 * texxf[0].shf_s - texxf[0].off_u) * texxf[0].scale_u;
        float vt0 = (t0 * texxf[0].shf_t - texxf[0].off_v) * texxf[0].scale_v;
        float vt1 = (t1 * texxf[0].shf_t - texxf[0].off_v) * texxf[0].scale_v;
        if (!flip) {
            q[0].u0 = us0; q[0].v0 = vt0; q[1].u0 = us1; q[1].v0 = vt0;
            q[2].u0 = us1; q[2].v0 = vt1; q[3].u0 = us0; q[3].v0 = vt1;
        } else {
            q[0].u0 = us0; q[0].v0 = vt0; q[1].u0 = us0; q[1].v0 = vt1;
            q[2].u0 = us1; q[2].v0 = vt1; q[3].u0 = us1; q[3].v0 = vt0;
        }
    } else {
        for (i = 0; i < 4; i++) q[i].u0 = q[i].v0 = 0;
    }
    for (i = 0; i < 6; i++) outv[nout++] = q[idx[i]];
    n64gfx_stats.rects++;
}

static u32 fill_rgba(void)
{
    if (st.cimg_siz == SIZ_16) /* two RGBA5551 pixels packed */
        return c5551(st.fillcolor >> 16) | 0xFF;
    return st.fillcolor;
}

/* ========================================================= DL WALKER */

static void present_to_xfb(void);

/* The GX actors and props (0xC2..0xC5) always depth-test and write Z. Screens
 * that run without a Z buffer (viSetUseZBuf(FALSE): the gunbarrel intro) never
 * clear it, so the player was tested against the Z of their own earlier frames and lost
 * more and more of his body once he turned and stood still. Clear the depth
 * once per frame before the first actor when the game has not done it. */
static int frame_depth_clean;
static void clear_frame_depth(void)
{
    flush();
    batch_mode = PM_SCREEN;
    apply_state();
    GX_SetScissor(0, 0, g_rmode->fbWidth, g_rmode->efbHeight);
    GX_SetViewport(0, 0, g_rmode->fbWidth, g_rmode->efbHeight, 1, 1);
    GX_SetZMode(GX_TRUE, GX_ALWAYS, GX_TRUE);
    GX_SetColorUpdate(GX_FALSE);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    texxf[0].valid = 0;
    gxs_reset();
    state_dirty = 0;
    do_rect(0, 0, (float)fb_w, (float)fb_h, 1.0f, 0, 0, 0, 0, 0, 0);
    flush();
    GX_SetColorUpdate(GX_TRUE);
    gxs_reset();
    state_dirty = 1;
    frame_depth_clean = 1;
}

static u32 dlhist[8][2], dlhist_n;
static void run_dl(u32 addr)
{
    u32 stack[18];
    int sp = 0;
    u32 pc = seg_addr(addr);
    int guard = 0;

    for (;;) {
        const u32 *cmd = (const u32 *)n64ptr(pc);
        u32 w0 = cmd[0], w1 = cmd[1];
        u8 op = w0 >> 24;
        pc += 8;
        if (++guard > 2000000) { log_printf("gfx: runaway display list\n"); return; }

        switch (op) {
        case 0x00: break; /* SPNOOP */
        case 0x0E: { /* port extension: screen-space sky triangle(s), data inline (see sky.c) */
            const float *d = (const float *)(cmd + 2);
            u32 nvert = (w0 & 0xFF) * 8 / 24, i;
            u32 cull = st.geom & 0x3000;
            float vsx = st.vp_scale[0] / 4.0f, vsy = st.vp_scale[1] / 4.0f;
            float vtx = st.vp_trans[0] / 4.0f, vty = st.vp_trans[1] / 4.0f;
            if (vsx < 0) vsx = -vsx;
            if (vsy < 0) vsy = -vsy;
            float wmax = 0, wmin = 1e30f, k;
            {
                u32 q;
                for (q = 0; q < nvert && q < 4; q++) {
                    float yy = d[q * 6 + 1];
                    if (yy < sky_ymin) sky_ymin = yy;
                    if (yy > sky_ymax) sky_ymax = yy;
                }
                sky_n++;
            }
            if (nvert > 4) nvert = 4;
            {
                static int nlog;
                if (0 && n64gfx_stats.tasks % 600 == 599 && nlog < 120) {
                    u32 q;
                    nlog++;
                    for (q = 0; q < nvert; q++)
                        log_printf("sky t%u v%u: x %.1f y %.1f w %.3f s %.1f t %.1f c %08x\n", (unsigned)n64gfx_stats.tasks, q,
                                   d[q * 6], d[q * 6 + 1], d[q * 6 + 2], d[q * 6 + 3], d[q * 6 + 4], *(const u32 *)&d[q * 6 + 5]);
                }
            }
            /* only relative w matters (positions are already on screen): scale
             * so the smallest w sits well past the near plane and is not clipped */
            for (i = 0; i < nvert; i++) if (d[i * 6 + 2] > wmax) wmax = d[i * 6 + 2];
            if (wmax <= 0) wmax = 1.0f;
            for (i = 0; i < nvert; i++) {
                float w = d[i * 6 + 2];
                if (w < wmax * 1e-3f) w = wmax * 1e-3f;
                if (w < wmin) wmin = w;
            }
            k = wmin < 1000.0f ? 1000.0f / wmin : 1.0f;
            for (i = 0; i < nvert; i++, d += 6) {
                Vert *v = &st.v[60 + i];
                v->hw = 0;
                u32 c = *(const u32 *)&d[5];
                float w = d[2] > wmax * 1e-3f ? d[2] : wmax * 1e-3f;
                w *= k;
                v->x = (d[0] - vtx) / vsx * w;
                v->y = -(d[1] - vty) / vsy * w;
                v->z = w * 0.999f;
                v->w = w;
                v->mode = PM_PERSP;
                v->s = d[3];
                v->t = d[4];
                v->r = c >> 24; v->g = c >> 16; v->b = c >> 8; v->a = c;
            }
            st.geom &= ~0x3000;
            flush();
            proj_sky = 1;
            if (nvert == 3) do_tri(60, 61, 62);
            if (nvert == 4) {
                /* sky.c hands quads over in either strip or perimeter order:
                 * order the corners around their centre, then fan */
                int idx[4] = { 60, 61, 62, 63 }, a, b;
                float ang[4], cx = 0, cy = 0;
                for (a = 0; a < 4; a++) { cx += st.v[60 + a].x / st.v[60 + a].w; cy += st.v[60 + a].y / st.v[60 + a].w; }
                cx *= 0.25f; cy *= 0.25f;
                for (a = 0; a < 4; a++) {
                    float dx = st.v[60 + a].x / st.v[60 + a].w - cx, dy = st.v[60 + a].y / st.v[60 + a].w - cy;
                    /* pseudo-angle, monotonic in the true angle */
                    float p = dx / (fabsf(dx) + fabsf(dy) + 1e-9f);
                    ang[a] = dy >= 0 ? 1.0f - p : 3.0f + p;
                }
                for (a = 1; a < 4; a++)
                    for (b = a; b > 0 && ang[b] < ang[b - 1]; b--) {
                        float tf = ang[b]; int ti = idx[b];
                        ang[b] = ang[b - 1]; idx[b] = idx[b - 1];
                        ang[b - 1] = tf; idx[b - 1] = ti;
                    }
                do_tri(idx[0], idx[1], idx[2]);
                do_tri(idx[0], idx[2], idx[3]);
            }
            flush();
            proj_sky = 0;
            st.geom |= cull;
            pc += (w0 & 0xFF) * 8;
            break;
        }
        case 0x01: { /* G_MTX */
            u32 p = (w0 >> 16) & 0xFF;
            float m[4][4];
            flush();
            mtx_load_n64(m, seg_addr(w1));
            if (p & 1) { /* projection */
                if (p & 2) memcpy(st.proj, m, sizeof(m));
                else mtx_mul(st.proj, m, st.proj);
                update_projinfo();
            } else {
                if ((p & 4) && st.mvtop < 9) {
                    memcpy(st.mv[st.mvtop + 1], st.mv[st.mvtop], sizeof(m));
                    st.mvtop++;
                }
                if (p & 2) memcpy(st.mv[st.mvtop], m, sizeof(m));
                else mtx_mul(st.mv[st.mvtop], m, st.mv[st.mvtop]);
                st.lights_dirty = 1;
            }
            st.mvp_dirty = 1;
            break;
        }
        case 0x03: { /* G_MOVEMEM */
            u32 idx = (w0 >> 16) & 0xFF;
            const u8 *p = n64ptr(seg_addr(w1));
            if (idx == 0x80) {
                int i;
                for (i = 0; i < 4; i++) {
                    st.vp_scale[i] = *(const s16 *)(p + i * 2);
                    st.vp_trans[i] = *(const s16 *)(p + 8 + i * 2);
                }
                flush();
            } else if (idx >= 0x86 && idx <= 0x94) {
                int l = (idx - 0x86) / 2, j;
                for (j = 0; j < 3; j++) {
                    st.lights[l].col[j] = p[j] / 255.0f;
                    st.lights[l].dir[j] = (s8)p[8 + j] / 127.0f;
                }
                st.lights_dirty = 1;
            } else if (idx == 0x82 || idx == 0x84) {
                int l = idx == 0x82 ? 0 : 1, j;
                for (j = 0; j < 3; j++) st.lookat[l][j] = (s8)p[8 + j] / 127.0f;
                st.lights_dirty = 1;
            }
            break;
        }
        case 0x04: { /* G_VTX */
            int n = ((w0 >> 20) & 15) + 1, v0 = (w0 >> 16) & 15;
            do_vtx(w1, n, v0);
            break;
        }
        case 0x06: /* G_DL */
            dlhist[dlhist_n++ & 7][0] = pc - 8, dlhist[(dlhist_n - 1) & 7][1] = w1;
            if (((w0 >> 16) & 0xFF) == 0) {
                if (sp < 18) stack[sp++] = pc;
            }
            pc = seg_addr(w1);
            break;
        case 0xBF: /* G_TRI1 */
            do_tri(((w1 >> 16) & 0xFF) / 10, ((w1 >> 8) & 0xFF) / 10, (w1 & 0xFF) / 10);
            break;
        case 0xB1: { /* G_TRI4: the game's own four-triangle command */
            int i;
            for (i = 0; i < 4; i++) {
                int x = (w1 >> (i * 8)) & 15, y = (w1 >> (i * 8 + 4)) & 15, z = (w0 >> (i * 4)) & 15;
                if (x || y || z) do_tri(x, y, z);
            }
            break;
        }
        case 0xBE: break; /* CULLDL: draw anyway */
        case 0xBD: /* POPMTX */
            flush();
            if (st.mvtop > 0) st.mvtop--;
            st.mvp_dirty = 1;
            st.lights_dirty = 1;
            break;
        case 0xBC: { /* MOVEWORD */
            u32 idx = w0 & 0xFF, off = (w0 >> 8) & 0xFFFF;
            switch (idx) {
            case 0x02: st.numlights = (int)((w1 - 0x80000000u) / 32) - 1;
                if (st.numlights < 0) st.numlights = 0;
                if (st.numlights > 7) st.numlights = 7;
                st.lights_dirty = 1;
                break;
            case 0x06: segtab[(off >> 2) & 15] = w1 & 0x00FFFFFF; break;
            case 0x08:
                if (st.fog_m != (s16)(w1 >> 16) || st.fog_o != (s16)(w1 & 0xFFFF)) {
                    state_changed();
                    st.fog_m = (s16)(w1 >> 16);
                    st.fog_o = (s16)(w1 & 0xFFFF);
                }
                break;
            case 0x0A: {
                int l = off / 0x20;
                if (l < 8 && !(off & 4)) {
                    st.lights[l].col[0] = (w1 >> 24) / 255.0f;
                    st.lights[l].col[1] = ((w1 >> 16) & 0xFF) / 255.0f;
                    st.lights[l].col[2] = ((w1 >> 8) & 0xFF) / 255.0f;
                }
                break;
            }
            default: break;
            }
            break;
        }
        case 0xBB: /* G_TEXTURE (scale only affects later G_VTX; tile/on affect binds) */
            if (st.tex_tile != (int)((w0 >> 8) & 7) || st.tex_on != (int)(w0 & 0xFF)) state_changed();
            st.tex_tile = (w0 >> 8) & 7;
            st.tex_on = w0 & 0xFF;
            st.tex_sc_s = (w1 >> 16) / 65536.0f;
            st.tex_sc_t = (w1 & 0xFFFF) / 65536.0f;
            if ((w1 >> 16) == 0xFFFF) st.tex_sc_s = 1.0f;
            if ((w1 & 0xFFFF) == 0xFFFF) st.tex_sc_t = 1.0f;
            break;
        case 0xBA: case 0xB9: { /* SETOTHERMODE_H / _L */
            u32 sft = (w0 >> 8) & 0xFF, len = w0 & 0xFF;
            u32 mask = (len >= 32 ? 0xFFFFFFFFu : ((1u << len) - 1)) << sft;
            {
                u32 *om = op == 0xBA ? &st.om_h : &st.om_l, nv = (*om & ~mask) | (w1 & mask);
                if (nv != *om) { state_changed(); *om = nv; }
            }
            break;
        }
        case 0xB8: /* ENDDL */
            if (sp == 0) { flush(); return; }
            pc = stack[--sp];
            break;
        case 0xB7: if ((st.geom | w1) != st.geom) { state_changed(); st.geom |= w1; } break;
        case 0xB6: if ((st.geom & ~w1) != st.geom) { state_changed(); st.geom &= ~w1; } break;
        case 0xB5: break; /* LINE3D */
        case 0xB4: st.rdphalf1 = w1; break;
        case 0xB3: st.rdphalf2 = w1; break;
        case 0xB2: break;
        case 0xC0: break; /* RDP NOOP */
        case 0xC8: /* GX opening animation. */
            if (render_hd) {
                flush();
                extern int wii_widescreen;
                if (wii_intro_draw(w0 & 255, w1, g_rmode->fbWidth, g_rmode->efbHeight, wii_widescreen)) {
                    dam_frame = 1;
                    gxs_reset();
                    memset(bind_memo,0,sizeof(bind_memo));
                    state_dirty = 1;
                }
            }
            break;
        case 0xC7: { /* Clear an independent split-screen depth rectangle. */
            float left = (w0 >> 12) & 0xFFF, top = w0 & 0xFFF;
            float right = (w1 >> 12) & 0xFFF, bottom = w1 & 0xFFF;
            flush();
            batch_mode = PM_SCREEN;
            apply_state();
            GX_SetScissor(0, 0, g_rmode->fbWidth, g_rmode->efbHeight);
            GX_SetViewport(0, 0, g_rmode->fbWidth, g_rmode->efbHeight, 1, 1);
            GX_SetZMode(GX_TRUE, GX_ALWAYS, GX_TRUE);
            GX_SetColorUpdate(GX_FALSE);
            GX_SetCullMode(GX_CULL_NONE);
            GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
            texxf[0].valid = 0;
            gxs_reset();
            state_dirty = 0;
            do_rect(left, top, right, bottom, 1.0f, 0, 0, 0, 0, 0, 0);
            flush();
            state_dirty = 1;
            frame_depth_clean = 1;
            break;
        }
        case 0xC6: /* Asset mode captured at the start of this display list. */
            if (w0==0xC6474658u && w1<=1 && (int)w1!=render_hd) {
                render_hd=(int)w1;
                texture_pack_set_render_mode(render_hd);
                memset(bind_memo,0,sizeof(bind_memo));
                state_dirty=1;
                graphics_mode_notice=120;
                log_printf("graphics mode: %s\n",render_hd?"Remaster":"N64 ROM");
            }
            break;

        case 0xC2: { /* Single-matrix Wii prop, position supplied by the game. */
            unsigned id = w0 & 0xFFFF;
            if (render_hd && st.projmode == PM_PERSP) {
                float model[4][4], clip[4][4];
                f32 sx = fabsf(st.vp_scale[0]) / 4.0f, sy = fabsf(st.vp_scale[1]) / 4.0f;
                f32 viewport[] = {(st.vp_trans[0] / 4.0f - sx) * efb_sx,
                                  (st.vp_trans[1] / 4.0f - sy) * efb_sy,
                                  2 * sx * efb_sx, 2 * sy * efb_sy};
                f32 x0=fmaxf(0,st.sc_ulx*efb_sx), y0=fmaxf(0,st.sc_uly*efb_sy);
                f32 x1=fminf(g_rmode->fbWidth,st.sc_lrx*efb_sx);
                f32 y1=fminf(g_rmode->efbHeight,st.sc_lry*efb_sy);
                if (x1 > x0 && y1 > y0) {
                    const u32 scissor[] = {(u32)x0,(u32)y0,(u32)(x1-x0),(u32)(y1-y0)};
                    flush();
                    if (!frame_depth_clean) clear_frame_depth();
                    mtx_load_n64(model,seg_addr(w1));
                    mtx_mul(clip,model,st.proj);
                    if (dam_prop_draw(id,clip,st.zA,st.zB,viewport,scissor,
                                      g_rmode->fbWidth,g_rmode->efbHeight,(w0>>16)&3)) {
                        gxs_reset();
                        memset(bind_memo,0,sizeof(bind_memo));
                        state_dirty=1;
                    }
                }
            }
            break;
        }
        case 0xC5: /* Attached head on a body with reversed shoulder slots. */
        case 0xC4: /* Body wearing a separately matched head. */
        case 0xC3: { /* Wii actor using the game animation matrices. */
            unsigned id=w0&511, count=(w0>>9)&63;
            if (render_hd && dam_actor_loaded(id,count) && st.projmode==PM_PERSP) {
                f32 sx=fabsf(st.vp_scale[0])/4.0f, sy=fabsf(st.vp_scale[1])/4.0f;
                f32 viewport[]={(st.vp_trans[0]/4.0f-sx)*efb_sx,
                                (st.vp_trans[1]/4.0f-sy)*efb_sy,
                                2*sx*efb_sx,2*sy*efb_sy};
                f32 x0=fmaxf(0,st.sc_ulx*efb_sx), y0=fmaxf(0,st.sc_uly*efb_sy);
                f32 x1=fminf(g_rmode->fbWidth,st.sc_lrx*efb_sx);
                f32 y1=fminf(g_rmode->efbHeight,st.sc_lry*efb_sy);
                if (x1>x0 && y1>y0) {
                    const u32 scissor[]={(u32)x0,(u32)y0,(u32)(x1-x0),(u32)(y1-y0)};
                    static f32 clips[64][4][4];
                    f32 model[4][4];
                    u32 addr=seg_addr(w1);
                    const u32 all_switches[2]={0xFFFFFFFF,0xFFFFFFFF};
                    const u32 *switches=all_switches;
                    if (w0&0x8000) {
                        const u32 *record=(const u32 *)n64ptr(addr);
                        addr=seg_addr(record[0]);
                        switches=record+1;
                    }
                    flush();
                    if (!frame_depth_clean) clear_frame_depth();
                    for (unsigned i=0;i<count;i++) {
                        unsigned index=i;
                        if ((w0>>24)==0xC5 && count>18) {
                            if (i==15) index=18;
                            if (i==18) index=15;
                        }
                        mtx_load_n64(model,addr+64*index);
                        mtx_mul(clips[i],model,st.proj);
                    }
                    dam_actor_draw(id,clips,st.zA,st.zB,viewport,scissor,switches,255-((w0>>16)&255),(w0>>24)==0xC4);
                    gxs_reset();
                    memset(bind_memo,0,sizeof(bind_memo));
                    state_dirty=1;
                }
            }
            break;
        }
        case 0xC1: /* Wii Dam background command */
            if (render_hd && w0 == 0xC1004744 && wii_dam_world_ready) {
                f32 sx = fabsf(st.vp_scale[0]) / 4.0f, sy = fabsf(st.vp_scale[1]) / 4.0f;
                f32 viewport[] = {(st.vp_trans[0] / 4.0f - sx) * efb_sx,
                                  (st.vp_trans[1] / 4.0f - sy) * efb_sy,
                                  2 * sx * efb_sx, 2 * sy * efb_sy};
                flush();
                {
                    extern int wii_cam_debug;
                    if (wii_cam_debug) {
                        const f32 *o = (const f32 *)n64ptr(w1);
                        log_printf("c1: zA %d zB %d origin %d %d %d proj3 %d %d %d %d proj0 %d %d %d\n", (int)(st.zA*1e6), (int)(st.zB*1000), (int)o[0], (int)o[1], (int)o[2],
                                   (int)(st.proj[3][0]*100), (int)(st.proj[3][1]*100), (int)(st.proj[3][2]*100), (int)(st.proj[3][3]*100),
                                   (int)(st.proj[0][0]*1000), (int)(st.proj[1][0]*1000), (int)(st.proj[2][0]*1000));
                    }
                }
                if (dam_world_draw((const f32 *)n64ptr(w1), st.proj, st.zA, st.zB, viewport,
                                   g_rmode->fbWidth, g_rmode->efbHeight)) {
                    static int viewport_stage = -1;
                    static unsigned viewport_seen;
                    extern int wii_test_multiplayer;
                    if (wii_test_multiplayer) {
                        extern int bossGetStageNum(void);
                        int stage = bossGetStageNum();
                        if (stage != viewport_stage) {
                            viewport_stage = stage;
                            viewport_seen = 0;
                        }
                        unsigned index = (viewport[0] > g_rmode->fbWidth / 4) +
                                         2 * (viewport[1] > g_rmode->efbHeight / 4);
                        if (!(viewport_seen & (1u << index))) {
                            viewport_seen |= 1u << index;
                            log_printf("multiplayer test: HD world viewport %u %d,%d %dx%d\n",
                                       index, (int)viewport[0], (int)viewport[1], (int)viewport[2], (int)viewport[3]);
                        }
                    }
                    dam_frame = 1;
                    gxs_reset();
                    memset(bind_memo, 0, sizeof(bind_memo));
                    state_dirty = 1;
                }
            }
            break;

        /* ---------------- RDP */
        case 0xE4: case 0xE5: { /* TEXRECT / FLIP: followed by RDPHALF_1/2 */
            const u32 *h1 = (const u32 *)n64ptr(pc), *h2 = (const u32 *)n64ptr(pc + 8);
            float lrx = ((w0 >> 12) & 0xFFF) / 4.0f, lry = (w0 & 0xFFF) / 4.0f;
            float ulx = ((w1 >> 12) & 0xFFF) / 4.0f, uly = (w1 & 0xFFF) / 4.0f;
            int tile = (w1 >> 24) & 7;
            float s = (s16)(h1[1] >> 16) / 32.0f, t = (s16)(h1[1] & 0xFFFF) / 32.0f;
            float dsdx = (s16)(h2[1] >> 16) / 1024.0f, dtdy = (s16)(h2[1] & 0xFFFF) / 1024.0f;
            u32 cyc = (st.om_h >> 20) & 3;
            int savet = st.tex_tile;
            pc += 16;
            if (cyc >= 2) { lrx += 1; lry += 1; }
            if (cyc == 2) dsdx /= 4.0f;
            if (tile != st.tex_tile || batch_mode != PM_SCREEN) { flush(); state_dirty = 1; }
            st.tex_tile = tile;
            batch_mode = PM_SCREEN;
            if (tex_check) tex_recheck();
            if (state_dirty) apply_state();
            {
                float s1 = s + dsdx * (op == 0xE4 ? (lrx - ulx) : (lry - uly));
                float t1 = t + dtdy * (op == 0xE4 ? (lry - uly) : (lrx - ulx));
                u32 c = (u32)st.prim[0] << 24 | (u32)st.prim[1] << 16 | (u32)st.prim[2] << 8 | st.prim[3];
                do_rect(ulx, uly, lrx, lry, (st.om_l & 4) ? st.primdepth / 65535.0f : 0.0f, c, s, t, s1, t1,
                        op == 0xE5);
            }
            st.tex_tile = savet;
            if (savet != tile) { flush(); state_dirty = 1; }
            break;
        }
        case 0xE6: case 0xE7: case 0xE8: break; /* syncs */
        case 0xE9: /* FULLSYNC */
            flush();
            present_to_xfb();
            break;
        case 0xED: /* SETSCISSOR */
            if (st.sc_ulx == ((w0 >> 12) & 0xFFF) / 4.0f && st.sc_uly == (w0 & 0xFFF) / 4.0f &&
                st.sc_lrx == ((w1 >> 12) & 0xFFF) / 4.0f && st.sc_lry == (w1 & 0xFFF) / 4.0f) break;
            state_changed();
            st.sc_ulx = ((w0 >> 12) & 0xFFF) / 4.0f;
            st.sc_uly = (w0 & 0xFFF) / 4.0f;
            st.sc_lrx = ((w1 >> 12) & 0xFFF) / 4.0f;
            st.sc_lry = (w1 & 0xFFF) / 4.0f;
            break;
        case 0xEE: st.primdepth = w1 >> 16; break;
        case 0xEF: if (st.om_h != (w0 & 0x00FFFFFF) || st.om_l != w1) { state_changed(); st.om_h = w0 & 0x00FFFFFF; st.om_l = w1; } break;
        case 0xF0: load_tlut((w1 >> 24) & 7, (w0 >> 12) & 0xFFF, w0 & 0xFFF, (w1 >> 12) & 0xFFF); tex_check = 1; break;
        case 0xF2: { /* SETTILESIZE */
            Tile *t = &st.tile[(w1 >> 24) & 7];
            if (t->uls == ((w0 >> 12) & 0xFFF) && t->ult == (w0 & 0xFFF) && t->lrs == ((w1 >> 12) & 0xFFF) && t->lrt == (w1 & 0xFFF)) break;
            state_changed();
            t->uls = (w0 >> 12) & 0xFFF; t->ult = w0 & 0xFFF;
            t->lrs = (w1 >> 12) & 0xFFF; t->lrt = w1 & 0xFFF;
            break;
        }
        case 0xF3: { /* LOADBLOCK */
            int t = (w1 >> 24) & 7;
            load_block(t, (w0 >> 12) & 0xFFF, w0 & 0xFFF, (w1 >> 12) & 0xFFF, w1 & 0xFFF);
            tex_check = 1;
            break;
        }
        case 0xF4: { /* LOADTILE */
            int t = (w1 >> 24) & 7;
            Tile *ti = &st.tile[t];
            if (ti->uls != ((w0 >> 12) & 0xFFF) || ti->ult != (w0 & 0xFFF) || ti->lrs != ((w1 >> 12) & 0xFFF) || ti->lrt != (w1 & 0xFFF))
                state_changed();
            ti->uls = (w0 >> 12) & 0xFFF; ti->ult = w0 & 0xFFF;
            ti->lrs = (w1 >> 12) & 0xFFF; ti->lrt = w1 & 0xFFF;
            load_tile(t, ti->uls, ti->ult, ti->lrs, ti->lrt);
            tex_check = 1;
            break;
        }
        case 0xF5: { /* SETTILE */
            Tile *t = &st.tile[(w1 >> 24) & 7], o = *t;
            t->fmt = (w0 >> 21) & 7; t->siz = (w0 >> 19) & 3;
            t->line = (w0 >> 9) & 0x1FF; t->tmem = w0 & 0x1FF;
            t->palette = (w1 >> 20) & 15;
            t->cmt = (w1 >> 18) & 3; t->maskt = (w1 >> 14) & 15; t->shiftt = (w1 >> 10) & 15;
            t->cms = (w1 >> 8) & 3; t->masks = (w1 >> 4) & 15; t->shifts = w1 & 15;
            if (memcmp(&o, t, sizeof(Tile))) { Tile n = *t; *t = o; state_changed(); *t = n; }
            break;
        }
        case 0xF6: { /* FILLRECT */
            float lrx = ((w0 >> 12) & 0xFFF) / 4.0f, lry = (w0 & 0xFFF) / 4.0f;
            float ulx = ((w1 >> 12) & 0xFFF) / 4.0f, uly = (w1 & 0xFFF) / 4.0f;
            u32 cyc = (st.om_h >> 20) & 3;
            if (cyc >= 2) { lrx += 1; lry += 1; }
            if (st.cimg == st.zimg) {
                /* depth clear: write far Z only */
                flush();
                batch_mode = PM_SCREEN;
                apply_state();
                GX_SetZMode(GX_TRUE, GX_ALWAYS, GX_TRUE);
                GX_SetColorUpdate(GX_FALSE);
                GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
                gxs_reset();
                state_dirty = 0;
                do_rect(ulx, uly, lrx, lry, 1.0f, 0, 0, 0, 0, 0, 0);
                flush();
                state_dirty = 1;
                frame_depth_clean = 1;
            } else if (cyc == 3) {
                fill_n++; if (uly < fill_ymin) fill_ymin = uly; if (lry > fill_ymax) fill_ymax = lry;
                if (n64gfx_texlog && n64gfx_stats.tasks % 300 == 7)
                    log_printf("fill: %.0f,%.0f-%.0f,%.0f fill %08x rgba %08x fog %02x%02x%02x%02x\n", ulx, uly, lrx, lry,
                               (unsigned)st.fillcolor, (unsigned)fill_rgba(), st.fogc[0], st.fogc[1], st.fogc[2], st.fogc[3]);
                if (batch_mode != PM_SCREEN) { flush(); state_dirty = 1; batch_mode = PM_SCREEN; }
                texxf[0].valid = 0;
                do_rect(ulx, uly, lrx, lry, 0.0f, fill_rgba(), 0, 0, 0, 0, 0);
            } else {
                u32 c = (u32)st.prim[0] << 24 | (u32)st.prim[1] << 16 | (u32)st.prim[2] << 8 | st.prim[3];
                do_rect(ulx, uly, lrx, lry, (st.om_l & 4) ? st.primdepth / 65535.0f : 0.0f, c, 0, 0, 0, 0, 0);
            }
            break;
        }
        case 0xF7: if (st.fillcolor != w1) { state_changed(); st.fillcolor = w1; } break;
        case 0xF8: if (*(u32 *)st.fogc == w1) break; state_changed(); st.fogc[0] = w1 >> 24; st.fogc[1] = w1 >> 16; st.fogc[2] = w1 >> 8; st.fogc[3] = w1; break;
        case 0xF9: if (*(u32 *)st.blend == w1) break; state_changed(); st.blend[0] = w1 >> 24; st.blend[1] = w1 >> 16; st.blend[2] = w1 >> 8; st.blend[3] = w1; break;
        case 0xFA: if (*(u32 *)st.prim == w1 && st.prim_lodfrac == (w0 & 0xFF)) break; state_changed(); st.prim[0] = w1 >> 24; st.prim[1] = w1 >> 16; st.prim[2] = w1 >> 8; st.prim[3] = w1;
                   st.prim_lodfrac = w0 & 0xFF; break;
        case 0xFB: if (*(u32 *)st.env == w1) break; state_changed(); st.env[0] = w1 >> 24; st.env[1] = w1 >> 16; st.env[2] = w1 >> 8; st.env[3] = w1; break;
        case 0xFC: if (st.comb_hi == (w0 & 0x00FFFFFF) && st.comb_lo == w1) break; state_changed(); st.comb_hi = w0 & 0x00FFFFFF; st.comb_lo = w1; break;
        case 0xFD: /* SETTIMG */
            st.timg = seg_addr(w1);
            st.timg_siz = (w0 >> 19) & 3;
            st.timg_w = (w0 & 0xFFF) + 1;
            break;
        case 0xFE: st.zimg = seg_addr(w1); break;
        case 0xFF: { /* SETCIMG */
            u32 a = seg_addr(w1), w = (w0 & 0xFFF) + 1;
            flush();
            st.cimg = a;
            st.cimg_w = w;
            st.cimg_siz = (w0 >> 19) & 3;
            if (a != st.zimg && w >= 160 && w <= 640 && w != fb_w) {
                fb_w = w;
                fb_h = w * 3 / 4;
                efb_sx = (float)g_rmode->fbWidth / fb_w;
                efb_sy = (float)g_rmode->efbHeight / fb_h;
            }
            state_dirty = 1;
            break;
        }
        case 0xEC: case 0xEB: case 0xEA: break; /* convert / key */
        default:
            n64gfx_stats.unknown_ops++;
            n64gfx_stats.last_unknown = w0;
            if (n64gfx_stats.unknown_ops < 8) {
                int h;
                log_printf("gfx: unknown op %08x %08x at %08x sp %d\n", w0, w1, pc - 8, sp);
                if (n64gfx_stats.unknown_ops == 1)
                    for (h = 0; h < 8; h++) log_printf("  dl %08x -> %08x\n", dlhist[(dlhist_n + h) & 7][0], dlhist[(dlhist_n + h) & 7][1]);
            }
            break;
        }
    }
}

/* ============================================================ OUTPUT */

static int cfb_slot(u32 cfb)
{
    const void *front = VIDEO_GetCurrentFramebuffer();
    const void *queued = VIDEO_GetNextFramebuffer();
    int slot = -1;
    for (int i = 0; i < 3; i++) {
        if (g_xfb[i] == front || g_xfb[i] == queued) continue;
        if (xfb_cfb[i] == cfb) { slot = i; break; }
        if (slot < 0 || xfb_age[i] < xfb_age[slot]) slot = i;
    }
    if (slot < 0) return -1;
    xfb_age[slot] = ++present_serial;
    xfb_cfb[slot] = cfb;
    return slot;
}

/* ---- FPS counter: frames presented per second of (emulated) time, drawn
 * as 7-segment digits in the top-left corner before the EFB copy */
static u64 fps_t0;
static int fps_frames;
int n64gfx_show_fps; /* "fps" file next to boot.dol */
static int fps_x10; /* last measured fps * 10 */
static int rms_x10; /* renderer CPU ms per frame * 10 */
static u64 rnd_ticks;

static void ov_rect(float x0, float y0, float x1, float y1)
{
    GX_MatrixIndex1x8(0); GX_Position3f32(x0, y0, -0.5f); GX_Color1u32(0xFFFF40FF); GX_TexCoord2f32(0, 0); GX_TexCoord2f32(0, 0);
    GX_MatrixIndex1x8(0); GX_Position3f32(x1, y0, -0.5f); GX_Color1u32(0xFFFF40FF); GX_TexCoord2f32(0, 0); GX_TexCoord2f32(0, 0);
    GX_MatrixIndex1x8(0); GX_Position3f32(x1, y1, -0.5f); GX_Color1u32(0xFFFF40FF); GX_TexCoord2f32(0, 0); GX_TexCoord2f32(0, 0);
    GX_MatrixIndex1x8(0); GX_Position3f32(x0, y1, -0.5f); GX_Color1u32(0xFFFF40FF); GX_TexCoord2f32(0, 0); GX_TexCoord2f32(0, 0);
}

static void draw_num(int v, float y);
static void draw_fps(void)
{
    draw_num(fps_x10, 12);
    draw_num(rms_x10, 36);
}
static void draw_num(int v, float y)
{
    static const u8 seg[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};
    int digits[4], nd = 0, i, k, nq = 0;
    float x = 12, w = 10, h = 18, t = 3;
    Mtx44 o;
    if (v > 9999) v = 9999;
    digits[nd++] = v / 100 % 10 ? v / 100 % 10 : -1;
    if (v < 100) digits[0] = -1;
    digits[nd++] = v / 10 % 10;
    digits[nd++] = -2; /* decimal point */
    digits[nd++] = v % 10;
    for (i = 0; i < nd; i++) {
        if (digits[i] == -2) { nq++; continue; }
        if (digits[i] < 0) continue;
        for (k = 0; k < 7; k++) if (seg[digits[i]] >> k & 1) nq++;
    }
    guOrtho(o, 0.0f, (f32)g_rmode->efbHeight, 0.0f, (f32)g_rmode->fbWidth, 0.0f, 1.0f);
    GX_LoadProjectionMtx(o, GX_ORTHOGRAPHIC);
    GX_SetViewport(0.0f, 0.0f, (f32)g_rmode->fbWidth, (f32)g_rmode->efbHeight, 0.0f, 1.0f);
    GX_SetScissor(0, 0, g_rmode->fbWidth, g_rmode->efbHeight);
    GX_SetNumTevStages(1);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetFog(GX_FOG_NONE, 0, 1, 0, 1, (GXColor){0, 0, 0, 0});
    GX_SetCullMode(GX_CULL_NONE);
    if (!n64gfx_show_fps) return; /* state above is reused by the graphics notice */
    GX_Begin(GX_QUADS, GX_VTXFMT1, nq * 4);
    for (i = 0; i < nd; i++) {
        int d = digits[i];
        if (d == -2) { ov_rect(x, y + h - t, x + t, y + h); x += t + 4; continue; }
        if (d >= 0) {
            u8 m = seg[d];
            if (m & 0x01) ov_rect(x, y, x + w, y + t);                       /* a */
            if (m & 0x02) ov_rect(x + w - t, y, x + w, y + h / 2);           /* b */
            if (m & 0x04) ov_rect(x + w - t, y + h / 2, x + w, y + h);       /* c */
            if (m & 0x08) ov_rect(x, y + h - t, x + w, y + h);               /* d */
            if (m & 0x10) ov_rect(x, y + h / 2, x + t, y + h);               /* e */
            if (m & 0x20) ov_rect(x, y, x + t, y + h / 2);                   /* f */
            if (m & 0x40) ov_rect(x, y + (h - t) / 2, x + w, y + (h + t) / 2); /* g */
        }
        x += w + 4;
    }
    GX_End();
}

static void draw_graphics_notice(void)
{
    static const u8 hd[][7] = {{17,17,17,31,17,17,17},{30,17,17,17,17,17,30}};
    static const u8 n64[][7] = {{17,25,25,21,19,19,17},{14,16,16,30,17,17,14},{18,18,18,31,2,2,2}};
    const u8 (*letters)[7]=render_hd?hd:n64;
    unsigned count=render_hd?2:3, n=0;
    if (!graphics_mode_notice) return;
    graphics_mode_notice--;
    for (unsigned i=0;i<count;i++)
        for (unsigned row=0;row<7;row++) n+=__builtin_popcount(letters[i][row]);
    /* Reuse the orthographic GX state set by draw_fps. */
    GX_Begin(GX_QUADS,GX_VTXFMT1,4*n);
    for (unsigned i=0;i<count;i++) {
        for (unsigned row=0;row<7;row++) {
            for (unsigned col=0;col<5;col++) {
                if (letters[i][row] & (16u>>col)) {
                    float x=g_rmode->fbWidth-86+i*18+col*3;
                    float y=20+row*3;
                    ov_rect(x,y,x+3,y+3);
                }
            }
        }
    }
    GX_End();
}

static void fps_tick(void)
{
    u64 now = gettime();
    if (!fps_t0) fps_t0 = now;
    fps_frames++;
    if (ticks_to_millisecs(now - fps_t0) >= 1000) {
        u32 us = (u32)ticks_to_microsecs(now - fps_t0);
        fps_x10 = (int)((u64)fps_frames * 10000000ull / us);
        rms_x10 = (int)(ticks_to_microsecs(rnd_ticks) / 100 / (fps_frames ? fps_frames : 1));
        n64gfx_stats.rms_x10 = rms_x10;
        rnd_ticks = 0;
        n64gfx_stats.fps_x10 = fps_x10;
        fps_frames = 0;
        fps_t0 = now;
    }
}

static void present_to_xfb(void)
{
    int slot;
    if (st.cimg == st.zimg || st.cimg == 0) return;
    slot = cfb_slot(st.cimg);
    if (slot < 0) return;
    fps_tick();
    draw_fps();
    draw_graphics_notice();
    gxs_reset();
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_SetColorUpdate(GX_TRUE);
    if (n64gfx_frame_hook) {
        u64 th = gettime();
        n64gfx_frame_hook(); /* screenshots etc.: not renderer time */
        th = gettime() - th;
        n64gfx_stats.hook_ticks += th;
        rnd_ticks -= th;
    }
    GX_CopyDisp(g_xfb[slot], dam_frame ? GX_TRUE : GX_FALSE);
    GX_Flush();
    frame_depth_clean = dam_frame; /* a clearing copy leaves far Z behind */
    dam_frame = 0;
    state_dirty = 1;
}

void n64gfx_swap(u32 cfb)
{
    int slot = -1;
    cfb &= 0x00FFFFFF;
    for (int i = 0; i < 3; i++)
        if (xfb_cfb[i] == cfb && (slot < 0 || xfb_age[i] > xfb_age[slot]))
            slot = i;
    if (slot < 0) return;
    if (VIDEO_GetNextFramebuffer() == g_xfb[slot]) return;
    GX_DrawDone(); /* the EFB copy must have landed */
    VIDEO_SetNextFramebuffer(g_xfb[slot]);
    VIDEO_Flush();
}

void n64gfx_run_task(u32 dl)
{
    n64gfx_stats.tasks++;
    batch_mode = -1;
    state_dirty = 1;
    nout = 0;
    u64 t0 = gettime();
    sky_n = fill_n = 0; sky_ymin = fill_ymin = 1e9f; sky_ymax = fill_ymax = -1e9f;
    run_dl(dl & 0x00FFFFFF);
    flush();
    tmem_materialize(); /* sources may change once the task is done */
    rnd_ticks += gettime() - t0;
}

void n64gfx_init(GXRModeObj *rmode, void *const xfb[3])
{
    Mtx id;
    int i;
    g_rmode = rmode;
    memcpy(g_xfb, xfb, sizeof(g_xfb));
    tc_arena = mem2_reserve(TC_ARENA);
    memset(&st, 0, sizeof(st));
    for (i = 0; i < 4; i++) st.mv[0][i][i] = st.proj[i][i] = 1.0f;
    st.mvp_dirty = 1;
    st.lights_dirty = 1;
    /* F3D DMEM defaults: lookat Y = (0,1,0), X = (1,0,0) */
    st.lookat[0][1] = 1.0f;
    st.lookat[1][0] = 1.0f;
    st.tex_sc_s = st.tex_sc_t = 1.0f;
    st.sc_lrx = 320; st.sc_lry = 240;
    update_projinfo();

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_PTNMTXIDX, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX1, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_TEX1, GX_TEX_ST, GX_F32, 0);
    guMtxIdentity(id);
    GX_LoadPosMtxImm(id, GX_PNMTX0);
    GX_SetCurrentMtx(GX_PNMTX0);
    GX_SetNumChans(1);
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    GX_SetNumTexGens(2);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GX_SetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX1, GX_IDENTITY);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetClipMode(GX_CLIP_ENABLE);
    GX_SetCopyClear((GXColor){0, 0, 0, 255}, GX_MAX_Z24);
    GX_SetDispCopySrc(0, 0, rmode->fbWidth, rmode->efbHeight);
    GX_SetDispCopyDst(rmode->fbWidth, rmode->xfbHeight);
    GX_SetDispCopyYScale((f32)rmode->xfbHeight / (f32)rmode->efbHeight);
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_CopyDisp(g_xfb[0], GX_TRUE); /* clear EFB */
    GX_Flush();
    gxs_reset();
}


