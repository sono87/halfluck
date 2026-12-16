#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "dam_world.h"
#include "log.h"
#include "wii_mem.h"
#include "texture_pack.h"

enum { FACILITY_STAGE = 34, DAM_TEXTURES = 160, DAM_MAX_DRAWS = 2048, DAM_MAX_BYTES = 16*1024*1024 };
typedef struct {
    u16 texture, blend;
    u32 flags, vertices, vertex_bytes, display, display_bytes;
    f32 low[3], high[3];
} Draw;
typedef struct { u16 w,h,format,sampling; u32 offset,bytes; } Atlas;

typedef struct {
    u8 *asset;
    const Draw *draws;
    GXTexObj atlas_objects[160];
    unsigned draw_count;
} DamScene;

volatile int wii_dam_world_ready;
static DamScene background, props;
static volatile int world_stage = -1;
static const char *cached_world;
static unsigned preload_generation;
static volatile u16 scene_fence;
static u8 *world_storage;
static u32 world_capacity;
enum { PROP_CAPACITY=4*1024*1024, ACTOR_CAPACITY=9*1024*1024, ACTOR_STREAM_BYTES=2*1024*1024 };
static u8 *prop_storage, *actor_storage, *actor_stream;
static volatile int prop_stage=-1, actor_stage=-1;
static int actors_multiplayer;
static volatile int intro_ready;
static int open_actors(const char *path);
extern int bossGetStageNum(void);
extern const char *app_path(const char *name);
typedef struct { int stage; const char *file; float scale, visibility; } CampaignWorld;
static const CampaignWorld campaign[] = {
    {33,"dam",0.23363999f,0.2f}, {FACILITY_STAGE,"facility",1.20648f*1.5601f,1},
    {36,"surface",0.45445713f*4.4241f,0.2f}, {43,"surface",0.45445713f*4.4241f,0.2f},
    {9,"bunker",0.53931433f*4.3197f,1.0f}, {20,"silo",0.47256002f*3.4398f,1.0f}, {26,"frigate",0.44757429f*2.7196f,1},
    {27,"bunker2",0.53931433f*4.3197f,1}, {24,"archives",0.50678575f*1.8397f,1.0f},
    {29,"streets",0.34187999f*2.3602f,1}, {30,"depot",0.21847887f*5.6802f,1},
    {25,"train",0.15019713f*5.1202f,1.0f}, {23,"control",0.49886572f*1.2392f,1.0f}, {39,"cavern",0.26824287f*7.4401f,1},
    {41,"cradle",0.23571429f*2.3206f,1}, {28,"aztec",0.35300568f*1.9193f,1},
    {32,"temple",0.25608f*4.2399f,1},
    /* Source coordinates use 100 / the original level table's final column. */
    {35,"runway",0.089571431f*(100.0f/4.5537338f),1},
    {22,"statuepark",0.107202865f*(100.0f/0.0801f),1},
    {37,"jungle",0.094662853f*(100.0f/6.6844921f),1},
    {31,"complex",0.94285715f*(100.0f/37.878788f),1},
    {38,"multitemple",0.47142857f*(100.0f/147.05882f),1},
    {45,"library",0.65999997f*(100.0f/37.878788f),1},
    {46,"library",0.65999997f*(100.0f/37.878788f),1},
    {48,"library",0.65999997f*(100.0f/37.878788f),1},
    {50,"caves",0.14142857f*(100.0f/10.123456f),1}
};
static const CampaignWorld *campaign_world(int stage)
{
    for (unsigned i=0;i<sizeof(campaign)/sizeof(campaign[0]);i++)
        if (campaign[i].stage==stage) return &campaign[i];
    return NULL;
}

static u8 prop_models[512], prop_blended[512];

static int within(u32 pos,u32 size,u32 minimum,u32 total)
{
    return pos >= minimum && !(pos & 31) && pos <= total && size <= total-pos;
}

static int check_draw(const Draw *d, const u8 *data, u32 minimum, u32 size,
                      u32 atlas_count, int is_props)
{
    u32 i, count, vertices;
    const u8 *dl;
    if (d->texture >= atlas_count || d->blend > 2 || (d->flags & 0xFFC0u) ||
        (is_props ? !(d->flags>>16) || (d->flags>>16)>=sizeof(prop_models) : d->flags>>16) ||
        d->vertex_bytes % 24 || !d->vertex_bytes ||
        !within(d->vertices,d->vertex_bytes,minimum,size) ||
        !d->display_bytes || d->display_bytes & 31 ||
        !within(d->display,d->display_bytes,minimum,size)) return 0;
    for (i=0;i<3;i++)
        if (!isfinite(d->low[i]) || !isfinite(d->high[i]) || d->low[i] > d->high[i]) return 0;
    dl=data+d->display;
    count=(u32)dl[1]*256+dl[2];
    vertices=d->vertex_bytes/24;
    if (dl[0]!=0x96 || !count || count%3 ||
        ((3+count*6+31)&~31u)!=d->display_bytes) return 0;
    for (i=0;i<count*3;i++) {
        unsigned idx=(u32)dl[3+2*i]*256+dl[4+2*i];
        if (idx>=vertices) return 0;
    }
    for (i=3+count*6;i<d->display_bytes;i++)
        if (dl[i]) return 0;
    return 1;
}

/* The cartridge's projection puts a far plane at w = m23/m22 (about 15000 on
 * Dam). The N64 RDP never clips there, but real Wii hardware does, so the HD
 * scenery past it vanished on a console (Dolphin kept drawing it). A zero m22
 * moves that plane to infinity; every depth shifts by the same constant, so the
 * order between world, props, actors and cartridge geometry stays the same. */
static inline f32 no_far_clip(f32 m22) { return fmaxf(0.0f,m22); }

/* Dam's HD mountain panorama is a cylinder whose open top fades out (alpha 0)
 * over the cartridge's cloud sky, which read as a blue bubble when looking up.
 * Close it with a dome from the panorama's opaque top edge to the zenith,
 * shaded from the colours along that edge to the panorama's sky colour, and
 * leave out the faded band whose edge formed the bubble. */
typedef struct { f32 x,y,z; u8 r,g,b,a; f32 u,v; } CapVertex;
#define CAP_RING 64
#define CAP_STEPS 8
static CapVertex sky_cap[CAP_RING*CAP_STEPS*3] ATTRIBUTE_ALIGN(32);
static unsigned sky_cap_count;

/* One texel of a GX CMPR texture (8x8 tiles of four 4x4 DXT1 blocks). */
static void cmpr_texel(const u8 *data,unsigned w,unsigned x,unsigned y,u32 rgb[3])
{
    const u8 *b=data+((y/8)*(w/8)+x/8)*32+(((y%8)/4)*2+(x%8)/4)*8;
    u16 c[2]={(u16)(b[0]<<8|b[1]),(u16)(b[2]<<8|b[3])};
    u32 p[4][3];
    for (unsigned i=0;i<2;i++) {
        p[i][0]=(c[i]>>11)*255/31; p[i][1]=((c[i]>>5)&63)*255/63; p[i][2]=(c[i]&31)*255/31;
    }
    for (unsigned k=0;k<3;k++) {
        if (c[0]>c[1]) { p[2][k]=(2*p[0][k]+p[1][k])/3; p[3][k]=(p[0][k]+2*p[1][k])/3; }
        else { p[2][k]=(p[0][k]+p[1][k])/2; p[3][k]=0; }
    }
    unsigned bit=30-2*((y%4)*4+x%4);
    unsigned idx=(b[4]<<24|b[5]<<16|b[6]<<8|b[7])>>bit&3;
    for (unsigned k=0;k<3;k++) rgb[k]=p[idx][k];
}

/* The panorama's sky colour at u: one texel row, averaged over 48 texels. */
static void sky_colour(const DamScene *scene,const Atlas *a,f32 u,unsigned row,u8 out[3])
{
    u32 sum[3]={0,0,0},rgb[3];
    f32 f=u-floorf(u);
    unsigned x=(unsigned)(f*a->w);
    for (unsigned i=0;i<48;i++) {
        cmpr_texel(scene->asset+a->offset,a->w,(x+a->w-24+i)%a->w,row,rgb);
        for (unsigned k=0;k<3;k++) sum[k]+=rgb[k];
    }
    for (unsigned k=0;k<3;k++) out[k]=sum[k]/48;
}

static void build_sky_cap(const DamScene *scene,const Atlas *atlases)
{
    f32 rx[CAP_RING],ry[CAP_RING],rz[CAP_RING],ru[CAP_RING],ang[CAP_RING];
    unsigned i,j,n=0,texture=0;
    f32 top_v=0;
    sky_cap_count=0;
    for (i=0;i<scene->draw_count && !n;i++) {
        const Draw *d=&scene->draws[i];
        if (!(d->flags&16) || d->blend!=0 || (d->flags>>16)) continue;
        const CapVertex *v=(const CapVertex *)(scene->asset+d->vertices);
        unsigned count=d->vertex_bytes/sizeof(CapVertex);
        f32 vmin=1e9f;
        for (j=0;j<count;j++) vmin=fminf(vmin,v[j].v);
        top_v=vmin;
        for (j=0;j<count && n<CAP_RING;j++) {
            if (v[j].v>vmin+1e-4f) continue;
            unsigned k;
            for (k=0;k<n;k++)   /* one ring vertex per position */
                if (fabsf(rx[k]-v[j].x)<1 && fabsf(rz[k]-v[j].z)<1 && fabsf(ru[k]-v[j].u)<1e-3f) break;
            if (k<n) continue;
            rx[n]=v[j].x; ry[n]=v[j].y; rz[n]=v[j].z; ru[n]=v[j].u; n++;
        }
        texture=d->texture;
    }
    if (n<3 || atlases[texture].format!=GX_TF_CMPR) return;
    const Atlas *a=&atlases[texture];
    /* one texel row inside the panorama's opaque top edge */
    unsigned ring_row=(unsigned)(top_v*a->h)+1;
    if (ring_row>=a->h) ring_row=a->h-1;
    f32 x0=rx[0],x1=rx[0],z0=rz[0],z1=rz[0],top=ry[0];
    for (i=1;i<n;i++) {
        x0=fminf(x0,rx[i]); x1=fmaxf(x1,rx[i]);
        z0=fminf(z0,rz[i]); z1=fmaxf(z1,rz[i]); top=fmaxf(top,ry[i]);
    }
    f32 cx=(x0+x1)*0.5f, cz=(z0+z1)*0.5f, radius=fmaxf(x1-x0,z1-z0)*0.5f;
    for (i=0;i<n;i++) ang[i]=atan2f(rz[i]-cz,rx[i]-cx);
    for (i=1;i<n;i++)   /* insertion sort by angle */
        for (j=i;j>0 && ang[j]<ang[j-1];j--) {
            f32 t;
            t=ang[j];ang[j]=ang[j-1];ang[j-1]=t; t=rx[j];rx[j]=rx[j-1];rx[j-1]=t;
            t=ry[j];ry[j]=ry[j-1];ry[j-1]=t; t=rz[j];rz[j]=rz[j-1];rz[j-1]=t;
            t=ru[j];ru[j]=ru[j-1];ru[j-1]=t;
        }
    /* zenith: the average sky colour of the whole top row */
    u32 avg[3]={0,0,0};
    for (i=0;i<64;i++) {
        u8 c[3];
        sky_colour(scene,a,i/64.0f,0,c);
        for (unsigned k=0;k<3;k++) avg[k]+=c[k];
    }
    CapVertex apex={cx,top+radius,cz,avg[0]/64,avg[1]/64,avg[2]/64,255,0,0};
    for (i=0;i<n;i++) {
        unsigned k=(i+1)%n;
        f32 u0=ru[i], u1=ru[k];
        while (u1-u0>0.5f) u1-=1.0f;
        while (u0-u1>0.5f) u1+=1.0f;
        for (unsigned s=0;s<CAP_STEPS;s++) {
            CapVertex *c=&sky_cap[sky_cap_count];
            for (unsigned e=0;e<2;e++) {
                f32 t=(f32)(s+e)/CAP_STEPS;
                u8 rgb[3];
                sky_colour(scene,a,u0+(u1-u0)*t,ring_row,rgb);
                c[e]=(CapVertex){rx[i]+(rx[k]-rx[i])*t,ry[i]+(ry[k]-ry[i])*t,rz[i]+(rz[k]-rz[i])*t,
                                 rgb[0],rgb[1],rgb[2],255,0,0};
            }
            c[2]=apex;
            sky_cap_count+=3;
        }
    }
    DCFlushRange(sky_cap,sizeof(sky_cap));
    log_printf("HD sky cap: %u ring vertices, top %d radius %d, zenith %u %u %u\n",
               n,(int)top,(int)radius,(unsigned)apex.r,(unsigned)apex.g,(unsigned)apex.b);
}

static void draw_sky_cap(void)
{
    unsigned i;
    GX_SetBlendMode(GX_BM_NONE,GX_BL_SRCALPHA,GX_BL_INVSRCALPHA,GX_LO_CLEAR);
    GX_SetZMode(GX_FALSE,GX_LEQUAL,GX_FALSE);
    GX_SetZCompLoc(GX_TRUE);
    GX_SetAlphaCompare(GX_ALWAYS,0,GX_AOP_AND,GX_ALWAYS,0);
    GX_SetTevOp(GX_TEVSTAGE0,GX_PASSCLR);
    GX_SetArray(GX_VA_POS,(void *)sky_cap,24);
    GX_SetArray(GX_VA_CLR0,(void *)((u8 *)sky_cap+12),24);
    GX_SetArray(GX_VA_TEX0,(void *)((u8 *)sky_cap+16),24);
    GX_InvVtxCache();
    GX_Begin(GX_TRIANGLES,GX_VTXFMT6,sky_cap_count);
    for (i=0;i<sky_cap_count;i++) {
        GX_Position1x16(i);
        GX_Color1x16(i);
        GX_TexCoord1x16(i);
    }
    GX_End();
    GX_SetTevOp(GX_TEVSTAGE0,GX_MODULATE);
}

/* Stage fog. The remaster's background programs blend every material toward
 * a per-environment colour by linear view depth,
 *     rgb = lerp(material, fog colour, (d - start) / (end - start)),
 * which is what keeps its far rock and trees hazy blue. fog.bin is the small
 * table the installer derives from the user's own executable (SLEN, little
 * endian: 32-byte header, 16-byte rows of id, start, end, r, g, b, flags).
 * On GX the depth comes from a position texgen into a clamped ramp and the
 * blend is a second TEV stage. */
static struct { int stage; f32 start, end; GXColor colour; } stage_fog={-1};
static u8 fog_ramp[256*4] ATTRIBUTE_ALIGN(32);
static GXTexObj fog_ramp_obj;
static int fog_ramp_ready, fog_on=-1;

static u32 le32(const u8 *p) { return p[0]|p[1]<<8|p[2]<<16|(u32)p[3]<<24; }
static f32 lef32(const u8 *p) { union { u32 u; f32 f; } v; v.u=le32(p); return v.f; }

static void load_stage_fog(int stage)
{
    u8 head[32], row[16];
    stage_fog.stage=-1;
    /* Dam only for now: it was compared against the remaster's own look.
     * Other stages carry rows too (night Surface fogs its panorama out),
     * and wait until each one is checked the same way. */
    if (stage!=33) return;
    FILE *f=fopen(app_path("fog.bin"),"rb");
    if (!f) return;
    if (fread(head,1,32,f)==32 && !memcmp(head,"SLEN",4) && le32(head+4)==1 && le32(head+12)==16) {
        u32 n=le32(head+8);
        for (u32 i=0;i<n && i<512 && fread(row,1,16,f)==16;i++) {
            f32 start=lef32(row+4), end=lef32(row+8);
            if ((int)le32(row)!=stage || !isfinite(start) || !isfinite(end) || end<=start) continue;
            stage_fog.stage=stage;
            stage_fog.start=start;
            stage_fog.end=end;
            stage_fog.colour=(GXColor){row[12],row[13],row[14],255};
            break;
        }
    }
    fclose(f);
    if (stage_fog.stage>=0)
        log_printf("HD fog: stage %d %.0f..%.0f colour %u %u %u\n",stage,stage_fog.start,stage_fog.end,
                   stage_fog.colour.r,stage_fog.colour.g,stage_fog.colour.b);
    if (!fog_ramp_ready) {
        /* I8 tiles are 8x4 texels: tile t holds x = 8t..8t+7, four rows. */
        for (unsigned t=0;t<32;t++)
            for (unsigned r=0;r<4;r++)
                for (unsigned i=0;i<8;i++) fog_ramp[t*32+r*8+i]=(u8)(t*8+i);
        DCFlushRange(fog_ramp,sizeof(fog_ramp));
        GX_InitTexObj(&fog_ramp_obj,fog_ramp,256,4,GX_TF_I8,GX_CLAMP,GX_CLAMP,GX_FALSE);
        GX_InitTexObjLOD(&fog_ramp_obj,GX_LINEAR,GX_LINEAR,0,0,0,GX_FALSE,GX_FALSE,GX_ANISO_1);
        fog_ramp_ready=1;
    }
}

/* Map model positions to fog amount 0..1 along the view depth: clip w is
 * -(view row 2 . p), in HD mesh units times the factor passed in
 * (visibility / level scale). */
static void fog_matrix(Mtx view, f32 visibility)
{
    Mtx m;
    f32 k=1.0f/(visibility*(stage_fog.end-stage_fog.start));
    for (unsigned j=0;j<3;j++) { m[0][j]=-view[2][j]*k; m[1][j]=0; m[2][j]=0; }
    m[0][3]=-view[2][3]*k-stage_fog.start/(stage_fog.end-stage_fog.start);
    m[1][3]=0.5f; m[2][3]=1.0f;
    GX_LoadTexMtxImm(m,GX_TEXMTX0,GX_MTX2x4);
}

static void fog_set(int on)
{
    if (on==fog_on) return;
    fog_on=on;
    if (!on) {
        GX_SetNumTexGens(1);
        GX_SetNumTevStages(1);
        return;
    }
    GX_SetNumTexGens(2);
    GX_SetTexCoordGen(GX_TEXCOORD1,GX_TG_MTX2x4,GX_TG_POS,GX_TEXMTX0);
    GX_LoadTexObj(&fog_ramp_obj,GX_TEXMAP1);
    GX_SetNumTevStages(2);
    GX_SetTevOrder(GX_TEVSTAGE1,GX_TEXCOORD1,GX_TEXMAP1,GX_COLORNULL);
    GX_SetTevSwapMode(GX_TEVSTAGE1,GX_TEV_SWAP0,GX_TEV_SWAP0);
    GX_SetTevKColor(GX_KCOLOR0,stage_fog.colour);
    GX_SetTevKColorSel(GX_TEVSTAGE1,GX_TEV_KCSEL_K0);
    GX_SetTevColorIn(GX_TEVSTAGE1,GX_CC_CPREV,GX_CC_KONST,GX_CC_TEXC,GX_CC_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE1,GX_TEV_ADD,GX_TB_ZERO,GX_CS_SCALE_1,GX_TRUE,GX_TEVPREV);
    GX_SetTevAlphaIn(GX_TEVSTAGE1,GX_CA_ZERO,GX_CA_ZERO,GX_CA_ZERO,GX_CA_APREV);
    GX_SetTevAlphaOp(GX_TEVSTAGE1,GX_TEV_ADD,GX_TB_ZERO,GX_CS_SCALE_1,GX_TRUE,GX_TEVPREV);
}

static int open_scene(const char *path, DamScene *scene, int is_props)
{
    FILE *f=fopen(path,"rb");
    long length;
    unsigned i, minimum;
    u32 header[8];
    const Atlas *atlases;
    if (!f) return 0;
    if (fseek(f,0,SEEK_END) || (length=ftell(f))<32 || length>DAM_MAX_BYTES ||
        fseek(f,0,SEEK_SET) || fread(header,1,32,f)!=32 ||
        header[0]!=(is_props?0x47575052:0x47574c56) || header[1]!=1 || header[2]!=(u32)length ||
        !header[3] || header[3]>(is_props?128:DAM_TEXTURES) || !header[4] || header[4]>DAM_MAX_DRAWS ||
        fseek(f,0,SEEK_SET)) goto bad;
    minimum=32+header[3]*sizeof(Atlas)+header[4]*sizeof(Draw);
    if (minimum>(u32)length) goto bad;
    u8 *asset=is_props?prop_storage:world_storage;
    if ((u32)length>(is_props?PROP_CAPACITY:world_capacity)) goto bad;
    if (!asset || fread(asset,1,length,f)!=(u32)length) goto bad;
    atlases=(const Atlas *)(asset+32);
    scene->draws=(const Draw *)(atlases+header[3]);
    unsigned mip_atlases=0;
    for (i=0;i<header[3];i++) {
        const Atlas *a=&atlases[i];
        unsigned clamp_t=a->sampling&1, lod=a->sampling>>1;
        if (lod>5 || !(a->w>>lod) || !(a->h>>lod) || a->w>(clamp_t?512:256) ||
            (a->w&(a->w-1)) || !a->h || a->h>256 || (a->h&(a->h-1)) ||
            (a->format!=GX_TF_RGBA8 && a->format!=GX_TF_CMPR) ||
            !within(a->offset,a->bytes,minimum,length)) goto bad;
        u32 texture_bytes=0;
        for (unsigned level=0;level<=lod;level++) {
            texture_bytes+=GX_GetTexBufferSize(a->w>>level,a->h>>level,a->format,GX_FALSE,0);
        }
        if (texture_bytes!=a->bytes) goto bad;
        GX_InitTexObj(&scene->atlas_objects[i],asset+a->offset,a->w,a->h,a->format,
                      GX_REPEAT,clamp_t?GX_CLAMP:GX_REPEAT,lod!=0);
        if (lod) {
            GX_InitTexObjLOD(&scene->atlas_objects[i],GX_LIN_MIP_LIN,GX_LINEAR,
                             0,lod,0,GX_ENABLE,GX_ENABLE,GX_ANISO_2);
            mip_atlases++;
        } else {
            GX_InitTexObjFilterMode(&scene->atlas_objects[i],GX_LINEAR,GX_LINEAR);
        }
    }
    for (i=0;i<header[4];i++)
        if (!check_draw(&scene->draws[i],asset,minimum,length,header[3],is_props)) goto bad;
    scene->asset=asset;
    scene->draw_count=header[4];
    DCFlushRange(asset,length);
    log_printf("Dam GX %s: %u draw lists and %u atlases loaded (%ld bytes, %u mipmapped)\n",
               is_props?"props":"background",scene->draw_count,header[3],length,mip_atlases);
    fclose(f);
    return 1;
bad:
    fclose(f);
    log_printf("Dam GX: cannot load %s bundle; using cartridge assets\n",
               is_props?"props":"background");
    return 0;
}

void dam_world_open(const char *path)
{
    wii_dam_world_ready=open_scene(path,&background,0);
}

void campaign_world_init(unsigned capacity)
{
    world_storage=mem2_reserve(capacity);
    if (world_storage) world_capacity=capacity;
    prop_storage=mem2_reserve(PROP_CAPACITY);
    actor_storage=mem2_reserve(ACTOR_CAPACITY);
    actor_stream=mem2_reserve(ACTOR_STREAM_BYTES);
    log_printf("HD memory: world %u KB, props %u KB, actors %u KB, stream %u KB, free %u KB\n",
               world_capacity/1024,prop_storage?PROP_CAPACITY/1024:0,
               actor_storage?ACTOR_CAPACITY/1024:0,actor_stream?ACTOR_STREAM_BYTES/1024:0,mem2_free()/1024);
}

int wii_hd_world_available(int stage)
{
    return wii_hd_assets_enabled && wii_dam_world_ready && world_stage==stage;
}

void campaign_world_sync(void)
{
    static unsigned generation;
    if (generation == preload_generation) return;
    generation = preload_generation;
    GX_InvalidateTexAll();
}

void campaign_world_end_task(void)
{
    int stage = bossGetStageNum();
    if (world_stage != stage && prop_stage != stage && actor_stage != stage &&
        !(stage == 90 && intro_ready)) return;
    u16 token = scene_fence + 1;
    if (!token) token = 1;
    GX_SetDrawSync(token);
    GX_Flush();
    scene_fence = token;
}

/* boss.c calls this between missions, after all scheduled display lists
 * have completed and before the next stage builds its first list. */
static void index_prop_models(int stage)
{
    memset(prop_models, 0, sizeof(prop_models));
    memset(prop_blended, 0, sizeof(prop_blended));
    for (unsigned i = 0; i < props.draw_count; i++) {
        const Draw *draw = &props.draws[i];
        unsigned id = draw->flags >> 16;
        prop_models[id] = 1;
        if (draw->blend == 1) prop_blended[id] = 1;
    }
    prop_stage = stage;
}

void campaign_world_preload(int stage)
{
    const CampaignWorld *entry = campaign_world(stage);
    extern int get_selected_num_players(void);
    int multiplayer = get_selected_num_players() > 1;
    if (stage == 90 ? intro_ready || !prop_storage : !entry || !entry->scale || !world_storage) return;
    if (stage == world_stage && stage == actor_stage && stage == prop_stage &&
        multiplayer == actors_multiplayer) {
        log_printf("HD preload: stage %d reused\n",stage);
        return;
    }
    u16 fence = scene_fence;
    for (unsigned i=0;fence && GX_GetDrawSync()!=fence;i++) {
        if (i==8) {
            log_printf("HD preload: stage %d deferred, GX fence pending\n",stage);
            return;
        }
        VIDEO_WaitVSync();
    }
    if (stage == 90) {
        prop_stage = -1;
        intro_ready = open_scene(app_path("intro.gwl"), &props, 1);
        if (intro_ready) index_prop_models(stage);
        actor_stage = -1;
        actors_multiplayer = 0;
        if (open_actors(app_path("a90.gwl"))) {
            actor_stage = 90;
            log_printf("HD cast: intro actors loaded\n");
        }
        preload_generation++;
        if (intro_ready) log_printf("HD intro: logo assets loaded\n");
        return;
    }
    intro_ready = 0;
    u64 start = gettime();
    char name[32];
    if (!cached_world || strcmp(cached_world,entry->file)) {
        wii_dam_world_ready = 0;
        world_stage = -1;
        cached_world = NULL;
        snprintf(name,sizeof(name),"%s.gwl",entry->file);
        sky_cap_count = 0;
        if (open_scene(app_path(name),&background,0)) {
            cached_world = entry->file;
            if (!strcmp(entry->file,"dam"))
                build_sky_cap(&background,(const Atlas *)(background.asset+32));
        }
    }
    if (cached_world) {
        load_stage_fog(stage);
        world_stage = stage;
        wii_dam_world_ready = 1;
        log_printf("HD world: stage %d %s loaded\n",stage,entry->file);
    }
    if (prop_stage != stage) {
        prop_stage = -1;
        snprintf(name,sizeof(name),"p%02d.gwl",stage);
        if (open_scene(app_path(name),&props,1) ||
            (multiplayer && open_scene(app_path("mp-props.gwl"),&props,1))) {
            index_prop_models(stage);
            log_printf("HD props: stage %d loaded\n",stage);
        }
    }
    if (multiplayer && actors_multiplayer && actor_stage >= 0) {
        actor_stage = stage;
    } else if (actor_stage != stage || multiplayer != actors_multiplayer) {
        actor_stage = -1;
        actors_multiplayer = multiplayer;
        snprintf(name,sizeof(name),"a%02d.gwl",stage);
        if (open_actors(app_path(multiplayer ? "mp-actors.gwl" : name))) {
            actor_stage=stage;
            log_printf("HD actors: stage %d loaded\n",stage);
        }
    }
    preload_generation++;
    log_printf("HD preload: stage %d ready before level setup (%u ms)\n",
               stage,(unsigned)ticks_to_millisecs(gettime()-start));
}

static int prop_loaded(unsigned id)
{
    return prop_stage==bossGetStageNum() && id<sizeof(prop_models) && prop_models[id];
}

int wii_dam_prop_blended(unsigned id)
{
    return prop_loaded(id) && prop_blended[id];
}

int wii_dam_prop_exists(unsigned id)
{
    return wii_hd_assets_enabled && prop_loaded(id);
}

static void gx_mesh_inputs(void)
{
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS,GX_INDEX16);
    GX_SetVtxDesc(GX_VA_CLR0,GX_INDEX16);
    GX_SetVtxDesc(GX_VA_TEX0,GX_INDEX16);
    GX_SetVtxAttrFmt(GX_VTXFMT6,GX_VA_POS,GX_POS_XYZ,GX_F32,0);
    GX_SetVtxAttrFmt(GX_VTXFMT6,GX_VA_CLR0,GX_CLR_RGBA,GX_RGBA8,0);
    GX_SetVtxAttrFmt(GX_VTXFMT6,GX_VA_TEX0,GX_TEX_ST,GX_F32,0);
}

static void gx_restore_inputs(void)
{
    Mtx id;
    guMtxIdentity(id);
    GX_LoadPosMtxImm(id,GX_PNMTX0);
    GX_SetNumTexGens(2);
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_PTNMTXIDX,GX_DIRECT);
    GX_SetVtxDesc(GX_VA_POS,GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0,GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX0,GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX1,GX_DIRECT);
}

/* The GX projection used here takes view-space X and Y directly and
 * W=-Z. Test each world-space box against the four side planes before
 * spending FIFO bandwidth on a display list. A small margin retains edges. */
static void side_planes(Mtx view, Mtx44 projection, f32 planes[4][4])
{
    for (unsigned side=0;side<4;side++) {
        unsigned axis=side/2;
        f32 sign=(side&1)?-1.0f:1.0f;
        for (unsigned k=0;k<4;k++)
            planes[side][k]=sign*projection[axis][axis]*view[axis][k]-1.01f*view[2][k];
    }
}

static int beyond_side_planes(const Draw *d,const f32 planes[4][4])
{
    for (unsigned side=0;side<4;side++) {
        const f32 *p=planes[side];
        f32 far=p[3];
        for (unsigned k=0;k<3;k++)
            far+=p[k]*(p[k]<0 ? d->low[k] : d->high[k]);
        if (far < -0.5f) return 1;
    }
    return 0;
}

#define SPLIT_W 1000.0f

/* Smallest w (distance along the view axis) of a list's bounding box. */
static f32 min_view_w(const Draw *d,Mtx view)
{
    f32 best=1e30f;
    for (unsigned c=0;c<8;c++) {
        f32 x=(c&1)?d->high[0]:d->low[0], y=(c&2)?d->high[1]:d->low[1], z=(c&4)?d->high[2]:d->low[2];
        f32 w=-(view[2][0]*x+view[2][1]*y+view[2][2]*z+view[2][3]);
        if (w<best) best=w;
    }
    return best;
}

/* Set depth back to (almost) the far value without touching colour. The
 * quad is drawn through the same perspective projection as the world, a
 * million units away, so its depth is computed exactly like the scenery's
 * and stays inside GX's 24-bit range on real hardware. */
static void reset_depth(Mtx44 projection)
{
    Mtx id;
    const f32 w=1.0e6f;
    f32 sx=w*(fabsf(projection[0][2])+2.0f)/fmaxf(fabsf(projection[0][0]),1e-6f);
    f32 sy=w*(fabsf(projection[1][2])+2.0f)/fmaxf(fabsf(projection[1][1]),1e-6f);
    guMtxIdentity(id);
    GX_LoadProjectionMtx(projection,GX_PERSPECTIVE);
    GX_LoadPosMtxImm(id,GX_PNMTX1);
    GX_SetCurrentMtx(GX_PNMTX1);
    GX_SetColorUpdate(GX_FALSE);
    GX_SetBlendMode(GX_BM_NONE,GX_BL_ONE,GX_BL_ZERO,GX_LO_CLEAR);
    GX_SetZMode(GX_TRUE,GX_ALWAYS,GX_TRUE);
    GX_SetZCompLoc(GX_TRUE);
    GX_SetAlphaCompare(GX_ALWAYS,0,GX_AOP_AND,GX_ALWAYS,0);
    GX_SetNumTexGens(0);
    GX_SetTevOrder(GX_TEVSTAGE0,GX_TEXCOORDNULL,GX_TEXMAP_NULL,GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0,GX_PASSCLR);
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS,GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT7,GX_VA_POS,GX_POS_XYZ,GX_F32,0);
    GX_Begin(GX_QUADS,GX_VTXFMT7,4);
    GX_Position3f32(-sx,-sy,-w); GX_Position3f32(sx,-sy,-w);
    GX_Position3f32(sx,sy,-w);   GX_Position3f32(-sx,sy,-w);
    GX_End();
    GX_SetColorUpdate(GX_TRUE);
    GX_SetCurrentMtx(GX_PNMTX0);
    GX_SetNumTexGens(1);
    GX_SetTevOrder(GX_TEVSTAGE0,GX_TEXCOORD0,GX_TEXMAP0,GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0,GX_MODULATE);
    gx_mesh_inputs();
}

static f32 fog_visibility;

static int draw_world(DamScene *scene,unsigned model,Mtx view,Mtx44 projection,
                      const f32 viewport[4],const u32 *scissor,u32 w,u32 h,unsigned phases)
{
    unsigned i,pass,submitted=0,culled=0;
    int last_state=-1, last_texture=-1;
    static int reported_stage=-1;
    f32 planes[4][4];
    if (!model) side_planes(view,projection,planes);
    int fogged=!model && scene==&background && fog_visibility>0 &&
               stage_fog.stage==bossGetStageNum() && fog_ramp_ready;
    if (fogged) fog_matrix(view,fog_visibility);
    fog_on=-1;
    GX_LoadProjectionMtx(projection,GX_PERSPECTIVE);
    GX_LoadPosMtxImm(view,GX_PNMTX0);
    GX_SetCurrentMtx(GX_PNMTX0);
    GX_SetViewport(viewport[0],viewport[1],viewport[2],viewport[3],0,1);
    u32 x0 = (u32)fminf(w, fmaxf(0, floorf(viewport[0])));
    u32 y0 = (u32)fminf(h, fmaxf(0, floorf(viewport[1])));
    u32 x1 = (u32)fminf(w, fmaxf(x0, ceilf(viewport[0]+viewport[2])));
    u32 y1 = (u32)fminf(h, fmaxf(y0, ceilf(viewport[1]+viewport[3])));
    if (scissor) GX_SetScissor(scissor[0],scissor[1],scissor[2],scissor[3]);
    else GX_SetScissor(x0,y0,x1-x0,y1-y0);
    GX_SetNumTexGens(1);
    GX_SetNumTevStages(1);
    GX_SetTevOrder(GX_TEVSTAGE0,GX_TEXCOORD0,GX_TEXMAP0,GX_COLOR0A0);
    GX_SetTevSwapMode(GX_TEVSTAGE0,GX_TEV_SWAP0,GX_TEV_SWAP0);
    GX_SetTevOp(GX_TEVSTAGE0,GX_MODULATE);
    GX_SetFog(GX_FOG_NONE,0,1,0,1,(GXColor){0,0,0,0});
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetColorUpdate(GX_TRUE);
    gx_mesh_inputs();
    Mtx44 distant_projection, decal_projection, distant_decals;
    memcpy(distant_projection,projection,sizeof(distant_projection));
    /* Keep the distant mountain mesh inside GX's far plane throughout the
     * moving game's changing projection. Near scenery retains its own depth. */
    distant_projection[2][2]=fmaxf(0.0f,distant_projection[2][2]);
    memcpy(decal_projection,projection,sizeof(decal_projection));
    memcpy(distant_decals,distant_projection,sizeof(distant_decals));
    /* A decal uses the same depth mapping as its surface plus a small bias. */
    decal_projection[2][2]+=0.00002f;
    distant_decals[2][2]+=0.00002f;
    /* Split depth: GX's 24-bit fixed-point depth is far coarser than
     * Dolphin's, and with the near plane at w~5 the lake and mountain foot
     * many thousands of units away z-fought on a console (blue water sliding
     * over the mountains, flicker). Lists wholly beyond SPLIT_W are drawn
     * first with their own near plane at SPLIT_W, then depth is reset and the
     * rest of the world follows with the cartridge's mapping, so props, actors
     * and cartridge geometry still sort against it exactly as before. */
    Mtx44 far_projection, far_decals;
    memcpy(far_projection,distant_projection,sizeof(far_projection));
    far_projection[2][2]=0.0f;
    far_projection[2][3]=-SPLIT_W;
    memcpy(far_decals,far_projection,sizeof(far_decals));
    far_decals[2][2]+=0.00002f;
    static const signed char world_steps[][2]={{0,-1},{1,-1},{2,1},{3,1},{4,1},{-1,0},{2,0},{3,0},{4,0}};
    static const signed char model_steps[][2]={{2,-1},{3,-1},{4,-1}};
    const signed char (*steps)[2]=model?model_steps:world_steps;
    unsigned step_count=model?3:9;
    for (unsigned step=0;step<step_count;step++) {
        int far_phase=steps[step][1];
        if (steps[step][0]<0) {
            fog_set(0);
            reset_depth(projection);
            fog_on=-1;
            last_state=last_texture=-1;
            continue;
        }
        pass=steps[step][0];
        if (model && !(phases & (pass==3 ? 2 : 1))) continue;
        int distant_active=0;
        if (pass==0) {
            /* The distant backdrop extends beyond the cartridge's far clip plane. */
            Mtx44 backdrop;
            memcpy(backdrop,projection,sizeof(backdrop));
            backdrop[2][2]=0.0f;
            backdrop[2][3]=-1.0f;
            GX_LoadProjectionMtx(backdrop,GX_PERSPECTIVE);
            if (!model && scene==&background && sky_cap_count) {
                fog_set(0);
                draw_sky_cap();
                fog_on=-1;
                last_state=last_texture=-1;
            }
        } else if (far_phase==1) {
            GX_LoadProjectionMtx(pass==4?far_decals:far_projection,GX_PERSPECTIVE);
        } else if (pass==2 || pass==3) {
            GX_LoadProjectionMtx(projection,GX_PERSPECTIVE);
        } else if (pass==4) {
            GX_LoadProjectionMtx(decal_projection,GX_PERSPECTIVE);
        }
        for (i=0;i<scene->draw_count;i++) {
            const Draw *d=&scene->draws[i];
            const u8 *base=scene->asset+d->vertices;
            if ((d->flags>>16)!=model) continue;
            int alpha=d->blend==1, cutout=d->blend==2, decal=d->flags&1;
            int panorama=d->flags&16;
            unsigned draw_pass=panorama?(alpha?1:0):decal?4:alpha?3:2;
            if (draw_pass!=pass) continue;
            if (pass==1 && !model && scene==&background && sky_cap_count) continue;
            if (far_phase>=0 && (min_view_w(d,view)>SPLIT_W)!=far_phase) continue;
            int distant=far_phase==0 && (pass==2 || pass==4) && (d->flags&32);
            if (!model && !panorama && beyond_side_planes(d,planes)) {
                if (far_phase!=1) culled++;
                continue;
            }
            if (far_phase!=1 && distant!=distant_active) {
                if (pass==4)
                    GX_LoadProjectionMtx(distant?distant_decals:decal_projection,GX_PERSPECTIVE);
                else
                    GX_LoadProjectionMtx(distant?distant_projection:projection,GX_PERSPECTIVE);
                distant_active=distant;
            }
            int fog=fogged && (d->flags&2);
            int state=alpha | (cutout<<1) | (decal<<2) | (panorama<<3) | (fog<<4);
            if (state!=last_state) {
                fog_set(fog);
                GX_SetBlendMode(alpha?GX_BM_BLEND:GX_BM_NONE,GX_BL_SRCALPHA,GX_BL_INVSRCALPHA,GX_LO_CLEAR);
                GX_SetZMode(!panorama,GX_LEQUAL,!alpha && !decal && !panorama);
                GX_SetZCompLoc(!cutout);
                GX_SetAlphaCompare(cutout?GX_GEQUAL:GX_ALWAYS,128,GX_AOP_AND,GX_ALWAYS,0);
                last_state=state;
            }
            if (d->texture!=last_texture) {
                GX_LoadTexObj(&scene->atlas_objects[d->texture],GX_TEXMAP0);
                last_texture=d->texture;
            }
            GX_SetArray(GX_VA_POS,(void *)base,24);
            GX_SetArray(GX_VA_CLR0,(void *)(base+12),24);
            GX_SetArray(GX_VA_TEX0,(void *)(base+16),24);
            GX_InvVtxCache();
            GX_CallDispList(scene->asset+d->display,d->display_bytes);
            submitted++;
        }
    }
    if (!model && reported_stage!=bossGetStageNum()) {
        reported_stage=bossGetStageNum();
        log_printf("HD GX stage %d: submitted %u of %u lists, %u outside view\n",
                   reported_stage,submitted,scene->draw_count,culled);
    }

    fog_set(0);
    gx_restore_inputs();
    return 1;
}

int wii_intro_available(void)
{
    return intro_ready && wii_hd_assets_enabled && bossGetStageNum() == 90;
}

static f32 intro_ease(f32 t)
{
    t = fmaxf(0, fminf(1, t));
    return t*t*(3-2*t);
}

static void intro_vertex(f32 x, f32 y, GXColor c)
{
    GX_Position3f32(x,y,0);
    GX_Color4u8(c.r,c.g,c.b,c.a);
}

static void intro_rect(f32 left, f32 top, f32 right, f32 bottom, GXColor a, GXColor b)
{
    GX_Begin(GX_QUADS,GX_VTXFMT5,4);
    intro_vertex(left,top,a); intro_vertex(right,top,a);
    intro_vertex(right,bottom,b); intro_vertex(left,bottom,b);
    GX_End();
}

static void intro_2d(u32 w, u32 h, int depth_clear)
{
    Mtx model;
    Mtx44 projection;
    guMtxIdentity(model);
    guOrtho(projection,0,h,0,w,0,1);
    projection[2][2] = 0;
    projection[2][3] = -.5f;
    GX_LoadProjectionMtx(projection,GX_ORTHOGRAPHIC);
    GX_LoadPosMtxImm(model,GX_PNMTX0);
    GX_SetCurrentMtx(GX_PNMTX0);
    GX_SetViewport(0,0,w,h,depth_clear?1:0,1);
    GX_SetScissor(0,0,w,h);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetZMode(depth_clear,GX_ALWAYS,depth_clear);
    GX_SetZCompLoc(GX_TRUE);
    GX_SetAlphaCompare(GX_ALWAYS,0,GX_AOP_AND,GX_ALWAYS,0);
    GX_SetBlendMode(depth_clear?GX_BM_NONE:GX_BM_BLEND,GX_BL_SRCALPHA,GX_BL_INVSRCALPHA,GX_LO_CLEAR);
    GX_SetFog(GX_FOG_NONE,0,1,0,1,(GXColor){0,0,0,0});
    GX_SetNumTexGens(0);
    GX_SetNumTevStages(1);
    GX_SetTevOrder(GX_TEVSTAGE0,GX_TEXCOORDNULL,GX_TEXMAP_NULL,GX_COLOR0A0);
    GX_SetTevSwapMode(GX_TEVSTAGE0,GX_TEV_SWAP0,GX_TEV_SWAP0);
    GX_SetTevOp(GX_TEVSTAGE0,GX_PASSCLR);
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS,GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0,GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT5,GX_VA_POS,GX_POS_XYZ,GX_F32,0);
    GX_SetVtxAttrFmt(GX_VTXFMT5,GX_VA_CLR0,GX_CLR_RGBA,GX_RGBA8,0);
}

static void intro_dot(f32 x, f32 y, f32 radius_x, f32 radius_y)
{
    const GXColor white = {230,230,230,255};
    GX_Begin(GX_TRIANGLEFAN,GX_VTXFMT5,34);
    intro_vertex(x,y,white);
    for (unsigned i=0;i<=32;i++) {
        const f32 angle = i * .19634954f;
        intro_vertex(x + radius_x*cosf(angle), y + radius_y*sinf(angle), white);
    }
    GX_End();
}

int wii_intro_draw(unsigned scene, unsigned tick, u32 w, u32 h, int widescreen)
{
    if (!intro_ready || scene < 1 || scene > 3) return 0;
    const GXColor black = {0,0,0,255};
    intro_2d(w,h,1);
    intro_rect(0,0,w,h,black,black);
    if (scene == 2) {
        intro_2d(w,h,0);
        const f32 radius_y = h/15.0f;
        const f32 radius_x = (w/(widescreen?16.0f/9.0f:4.0f/3.0f))/15.0f;
        const f32 y = h*(482.0f/960.0f);
        intro_dot((s16)(tick>>16)*(w/1280.0f),y,radius_x,radius_y);
        intro_dot((s16)tick*(w/1280.0f),y,radius_x,radius_y);
        gx_restore_inputs();
        return 1;
    }

    const int first = scene == 1;
    const f32 fade_in = intro_ease(tick / (first ? 58.0f : 20.0f));
    const f32 fade_out = first ? intro_ease((tick-192.0f)/56.0f) : 0;
    const f32 yaw = first ? (1-fade_in)*.32f : 0;
    const f32 scale = first ? .75f : 2.18f;
    const f32 aspect = widescreen ? 16.0f/9.0f : 4.0f/3.0f;
    Mtx view;
    Mtx44 projection;
    const f32 viewport[] = {0,0,w,h};
    guMtxIdentity(view);
    view[0][0]=view[2][2]=cosf(yaw)*scale;
    view[0][2]=sinf(yaw)*scale;
    view[2][0]=-view[0][2];
    view[1][1]=scale;
    view[2][3]=first ? -4.3f : -5.2f;
    guPerspective(projection,43,aspect,0.5f,30);
    draw_world(&props,first?1:2,view,projection,viewport,NULL,w,h,1);
    const u8 alpha = 255*fmaxf(1-fade_in,fade_out);
    if (alpha) {
        const GXColor overlay = {0,0,0,alpha};
        intro_2d(w,h,0);
        intro_rect(0,0,w,h,overlay,overlay);
    }
    gx_restore_inputs();
    return 1;
}

int dam_world_draw(const f32 origin[3],const f32 folded[4][4],f32 za,f32 zb,
                   const f32 viewport[4],u32 w,u32 h)
{
    Mtx view;
    Mtx44 projection={{0}};
    unsigned i,j;
    int stage=bossGetStageNum();
    if (!wii_dam_world_ready || world_stage!=stage || !isfinite(za) || !isfinite(zb)) return 0;
    const CampaignWorld *entry=campaign_world(stage);
    const f32 visibility=entry->visibility, level_scale=1.0f/entry->scale;
    /* Use the same clip-coordinate mapping as the cartridge room display lists. */
    for (i=0;i<3;i++) {
        unsigned column=i==2?3:i;
        f32 sign=i==2?-1.0f:1.0f;
        f32 offset=folded[3][column];
        for (j=0;j<3;j++) {
            view[i][j]=sign*folded[j][column]*visibility*level_scale;
            offset-=folded[j][column]*origin[j]*visibility;
        }
        view[i][3]=sign*offset;
    }
    projection[0][0]=projection[1][1]=1.0f;
    projection[2][2]=no_far_clip((1.0f-za)*0.5f);
    projection[2][3]=zb*0.5f;
    projection[3][2]=-1.0f;

    /* The fog table is in the remaster's own units, the HD mesh's: view
     * depth is those times visibility / scale. */
    fog_visibility=visibility*level_scale;
    int drawn=draw_world(&background, 0, view, projection, viewport, NULL, w, h, 3);
    fog_visibility=0;
    return drawn;
}

int dam_prop_draw(unsigned model,const f32 clip[4][4],f32 za,f32 zb,
                  const f32 viewport[4],const u32 scissor[4],u32 w,u32 h,unsigned phases)
{
    Mtx view;
    Mtx44 projection={{0}};
    static u8 logged[512];
    if (!prop_loaded(model)) return 0;
    for (unsigned j=0;j<4;j++) {
        view[0][j]=clip[j][0];
        view[1][j]=clip[j][1];
        view[2][j]=-clip[j][3];
    }
    projection[0][0]=projection[1][1]=1.0f;
    projection[2][2]=no_far_clip((1.0f-za)*0.5f);
    projection[2][3]=zb*0.5f;
    projection[3][2]=-1.0f;
    if (!logged[model]) {
        log_printf("Dam GX prop: model %u drawn\n",model);
        logged[model]=1;
    }
    return draw_world(&props,model,view,projection,viewport,scissor,w,h,phases?phases:3);
}

typedef struct { guVector eye, target; } DamCamera;

/* Ground-level views along the bridge, registered to the Dam pad table. */
static const DamCamera dam_cameras[] = {
    {{1027,23,-681}, {30,23,-877}},
    {{-548,25,-816}, {-1390,25,-723}},
    {{-2059,25,-239}, {-2805,25,299}},
    {{1027,23,-681}, {2225,23,-145}},
    {{-548,25,-816}, {30,25,-877}},
    {{-2059,25,-239}, {-1340,25,-770}},
};

unsigned dam_camera_count(void)
{
    return sizeof(dam_cameras)/sizeof(dam_cameras[0]);
}

void dam_camera_draw(unsigned pose, f32 blend, u32 width, u32 height, int widescreen)
{
    guVector up = {0,1,0};
    Mtx view;
    Mtx44 projection;
    f32 viewport[4] = {0,0,width,height};
    if (!wii_dam_world_ready || pose >= dam_camera_count()) return;
    DamCamera camera = dam_cameras[pose];
    if (blend>0 && pose+1<dam_camera_count()) {
        const DamCamera *next = &dam_cameras[pose+1];
        camera.eye.x += blend*(next->eye.x-camera.eye.x);
        camera.eye.y += blend*(next->eye.y-camera.eye.y);
        camera.eye.z += blend*(next->eye.z-camera.eye.z);
        camera.target.x += blend*(next->target.x-camera.target.x);
        camera.target.y += blend*(next->target.y-camera.target.y);
        camera.target.z += blend*(next->target.z-camera.target.z);
    }
    guLookAt(view, &camera.eye, &up, &camera.target);
    guPerspective(projection, 60.0f, widescreen ? 16.0f/9.0f : 4.0f/3.0f,
                  1.0f, 26000.0f);
    draw_world(&background, 0, view, projection, viewport, NULL, width, height, 3);
}

typedef struct {
    u16 model, atlas, blend, flags;
    u32 vertices, vertex_bytes, display, display_bytes, lane_count, reserved;
} ActorDraw;

typedef struct {
    f32 pos[3];
    u8 matrix, weight;
    u16 reserved;
} Influence;

typedef struct {
    u32 color;
    f32 u,v;
} ActorVertex;

typedef struct {
    f32 pos[3];
    u32 color;
    f32 u,v;
} DrawVertex;

static u8 *actor_asset;
static const ActorDraw *actor_draws;
static unsigned actor_stream_pos;
static u16 actor_first_draw[512], actor_next_draw[DAM_MAX_DRAWS];
static GXTexObj actor_atlases[192];
static u8 actor_required[512];
static u32 actor_watch_cuffs;

/* A zero field identifies the original four-influence layout. */
static unsigned actor_lanes(const ActorDraw *draw)
{
    return draw->lane_count ? draw->lane_count : 4;
}

static int check_actor_draw(const ActorDraw *d,const u8 *data,u32 min,u32 size,
                            unsigned atlas_count,u8 *required)
{
    unsigned count,vertices,i,k;
    unsigned lanes=actor_lanes(d);
    unsigned stride=lanes*sizeof(Influence)+sizeof(ActorVertex);
    if (d->model>=512 || d->atlas>=atlas_count || d->blend>2 ||
        lanes>4 || !d->vertex_bytes || d->vertex_bytes%stride ||
        !within(d->vertices,d->vertex_bytes,min,size) ||
        !d->display_bytes || (d->display_bytes&31) ||
        !within(d->display,d->display_bytes,min,size)) return 0;
    const u8 *dl=data+d->display;
    const u8 *base=data+d->vertices;
    count=(u32)dl[1]*256+dl[2];
    vertices=d->vertex_bytes/stride;
    if (dl[0]!=0x96 || !count || count%3 ||
        ((3+count*6+31)&~31u)!=d->display_bytes) return 0;
    for (i=0;i<vertices;i++) {
        unsigned weight=0;
        const Influence *influences=(const Influence *)(base+i*stride);
        const ActorVertex *v=(const ActorVertex *)(influences+lanes);
        for (k=0;k<lanes;k++) {
            const Influence *q=&influences[k];
            weight+=q->weight;
            if (q->matrix>=64 || !isfinite(q->pos[0]) ||
                !isfinite(q->pos[1]) || !isfinite(q->pos[2])) return 0;
            if (q->weight && q->matrix>=*required) *required=q->matrix+1;
        }
        if (weight!=255 || !isfinite(v->u) || !isfinite(v->v)) return 0;
    }
    for (i=0;i<count*3;i++)
        if ((u32)dl[3+2*i]*256+dl[4+2*i]>=vertices) return 0;
    for (i=3+count*6;i<d->display_bytes;i++)
        if (dl[i]) return 0;
    return 1;
}

static int open_actors(const char *path)
{
    FILE *f=fopen(path,"rb");
    long length;
    unsigned i,minimum;
    u32 h[8];
    u8 valid[512]={0};
    if (!f) return 0;
    if (fseek(f,0,SEEK_END) || (length=ftell(f))<32 || length>DAM_MAX_BYTES ||
        fseek(f,0,SEEK_SET) || fread(h,1,32,f)!=32 ||
        h[0]!=0x4757534B || (h[1]!=1 && h[1]!=2) || h[2]!=(u32)length ||
        !h[3] || h[3]>192 || !h[4] || h[4]>DAM_MAX_DRAWS ||
        fseek(f,0,SEEK_SET)) goto bad;
    minimum=32+h[3]*sizeof(Atlas)+h[4]*sizeof(ActorDraw);
    if (minimum>(u32)length || (u32)length>ACTOR_CAPACITY || !actor_stream) goto bad;
    u8 *data=actor_storage;
    if (!data || fread(data,1,length,f)!=(u32)length) goto bad;
    const Atlas *atlases=(const Atlas *)(data+32);
    const ActorDraw *draws=(const ActorDraw *)(atlases+h[3]);
    for (i=0;i<h[3];i++) {
        const Atlas *a=&atlases[i];
        if (!a->w || a->w>256 || (a->w&(a->w-1)) || !a->h || a->h>256 || (a->h&(a->h-1)) ||
            (a->format!=GX_TF_RGBA8 && a->format!=GX_TF_CMPR) ||
            GX_GetTexBufferSize(a->w,a->h,a->format,GX_FALSE,0)!=a->bytes ||
            !within(a->offset,a->bytes,minimum,length)) goto bad;
        GX_InitTexObj(&actor_atlases[i],data+a->offset,a->w,a->h,a->format,
                      GX_CLAMP,GX_CLAMP,GX_FALSE);
        GX_InitTexObjFilterMode(&actor_atlases[i],GX_LINEAR,GX_LINEAR);
    }
    for (i=0;i<h[4];i++) {
        if (draws[i].model>=sizeof(valid) ||
            !check_actor_draw(&draws[i],data,minimum,length,h[3],&valid[draws[i].model])) goto bad;
    }
    actor_asset=data;
    actor_draws=draws;
    actor_watch_cuffs=0;
    for (i=0;i<512;i++) actor_first_draw[i]=DAM_MAX_DRAWS;
    for (i=h[4];i>0;i--) {
        unsigned model=draws[i-1].model;
        actor_next_draw[i-1]=actor_first_draw[model];
        actor_first_draw[model]=i-1;
        if (model==340) {
            unsigned selector=draws[i-1].flags>>8;
            if (selector>=5 && selector<=10) actor_watch_cuffs|=1u<<(selector-1);
        }
    }
    memcpy(actor_required,valid,sizeof(valid));
    DCFlushRange(actor_asset,length);
    fclose(f);
    log_printf("Dam GX actors: %u draw lists and %u atlases loaded (%ld bytes)\n",h[4],h[3],length);
    return 1;
bad:
    fclose(f);
    log_printf("Dam GX actors: invalid bundle; using cartridge models\n");
    return 0;
}

int dam_actor_loaded(unsigned id,unsigned matrices)
{
    return actor_stage==bossGetStageNum() && id<sizeof(actor_required) && actor_required[id] &&
           actor_required[id]<=matrices && matrices<64;
}

int wii_dam_actor_exists(unsigned id,unsigned matrices)
{
    return wii_hd_assets_enabled && dam_actor_loaded(id,matrices);
}

u32 wii_dam_watch_cuffs(void)
{
    return actor_stage==bossGetStageNum() ? actor_watch_cuffs : 0;
}

static DrawVertex *actor_emit_vertices(const ActorDraw *d,const f32 clips[][4][4],u8 opacity)
{
    unsigned lanes=actor_lanes(d);
    unsigned stride=lanes*sizeof(Influence)+sizeof(ActorVertex);
    unsigned count=d->vertex_bytes/stride;
    unsigned bytes=(count*sizeof(DrawVertex)+31)&~31u;
    if (actor_stream_pos+bytes>ACTOR_STREAM_BYTES) {
        GX_DrawDone();
        actor_stream_pos=0;
    }
    DrawVertex *out=(DrawVertex *)(actor_stream+actor_stream_pos);
    const u8 *base=actor_asset+d->vertices;
    actor_stream_pos+=bytes;
    for (unsigned i=0;i<count;i++) {
        f32 a=0,b=0,c=0;
        const Influence *influences=(const Influence *)(base+i*stride);
        const ActorVertex *in=(const ActorVertex *)(influences+lanes);
        for (unsigned k=0;k<lanes;k++) {
            const Influence *q=&influences[k];
            if (!q->weight) continue;
            const f32 (*m)[4]=clips[q->matrix];
            f32 x=q->pos[0],y=q->pos[1],z=q->pos[2],f=q->weight*(1.0f/255.0f);
            a+=f*(x*m[0][0]+y*m[1][0]+z*m[2][0]+m[3][0]);
            b+=f*(x*m[0][1]+y*m[1][1]+z*m[2][1]+m[3][1]);
            c+=f*(x*m[0][3]+y*m[1][3]+z*m[2][3]+m[3][3]);
        }
        u32 color=in->color;
        if (opacity!=255) color=(color&0xFFFFFF00u)|((color&255)*opacity+127)/255;
        out[i]=(DrawVertex){{a,b,-c},color,in->u,in->v};
    }
    DCFlushRange(out,bytes);
    return out;
}

void dam_actor_draw(unsigned id,const f32 clips[][4][4],f32 za,f32 zb,
                    const f32 viewport[4],const u32 scissor[4],const u32 switches[2],u8 opacity,int separate_head)
{
    Mtx44 p={{0}};
    int watch=id==340;
    int weapon=id>=256 && id<384;
    int keep_head=separate_head || (id==2 && actor_stage==FACILITY_STAGE);
    if (id>=sizeof(actor_required)) return;
    static u8 logged[512];
    p[0][0]=p[1][1]=1.0f;
    p[2][2]=no_far_clip((1.0f-za)*0.5f);
    p[2][3]=zb*0.5f;
    p[3][2]=-1.0f;
    GX_LoadProjectionMtx(p,GX_PERSPECTIVE);
    GX_SetCurrentMtx(GX_PNMTX0);
    /* Keep the view model in front of the world while depth-testing its surfaces. */
    GX_SetViewport(viewport[0],viewport[1],viewport[2],viewport[3],0,weapon?0.001f:1.0f);
    GX_SetScissor(scissor[0],scissor[1],scissor[2],scissor[3]);
    GX_SetNumTexGens(1);
    GX_SetNumTevStages(1);
    GX_SetTevOrder(GX_TEVSTAGE0,GX_TEXCOORD0,GX_TEXMAP0,GX_COLOR0A0);
    GX_SetTevSwapMode(GX_TEVSTAGE0,GX_TEV_SWAP0,GX_TEV_SWAP0);
    GX_SetTevOp(GX_TEVSTAGE0,GX_MODULATE);
    GX_SetFog(GX_FOG_NONE,0,1,0,1,(GXColor){0,0,0,0});
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetColorUpdate(GX_TRUE);
    gx_mesh_inputs();
    for (unsigned pass=0;pass<2;pass++) {
        for (unsigned i=actor_first_draw[id];i!=DAM_MAX_DRAWS;i=actor_next_draw[i]) {
            const ActorDraw *d=&actor_draws[i];
            int alpha=d->blend==1,cut=d->blend==2;
            /* Bit zero marks the archive's generic, built-in head on bodies. */
            if (alpha!=(int)pass || (keep_head && (d->flags&1))) continue;
            unsigned selector=d->flags>>8;
            if (weapon && selector && (selector>64 ||
                !(switches[(selector-1)/32] & (1u<<((selector-1)%32))))) continue;
            int translucent=alpha || opacity<255;
            DrawVertex *v=actor_emit_vertices(d,clips,opacity);
            GX_SetBlendMode(translucent?GX_BM_BLEND:GX_BM_NONE,GX_BL_SRCALPHA,GX_BL_INVSRCALPHA,GX_LO_CLEAR);
            GX_SetZMode(GX_TRUE,GX_LEQUAL,!translucent);
            GX_SetZCompLoc(!cut);
            GX_SetAlphaCompare(cut?GX_GEQUAL:GX_ALWAYS,(opacity+1)/2,GX_AOP_AND,GX_ALWAYS,0);
            GX_LoadTexObj(&actor_atlases[d->atlas],GX_TEXMAP0);
            GX_SetArray(GX_VA_POS,&v->pos,24);
            GX_SetArray(GX_VA_CLR0,&v->color,24);
            GX_SetArray(GX_VA_TEX0,&v->u,24);
            GX_InvVtxCache();
            GX_CallDispList(actor_asset+d->display,d->display_bytes);
        }
    }
    gx_restore_inputs();
    static int logged_fade;
    if (opacity<255 && !logged_fade) {
        logged_fade=1;
        log_printf("Dam GX actor: body %u fading at alpha %u\n",id,opacity);
    }
    if (!logged[id]) {
        logged[id]=1;
        log_printf("Dam GX actor: %s %u drawn\n",watch?"watch":weapon?"weapon":id==400?"truck":id>=401&&id<=412?"animated prop":id>=480?"hat":id>=170&&id<256?"head":"body",
                   weapon?id-256:id>=170&&id<256?id-128:id);
    }
}

