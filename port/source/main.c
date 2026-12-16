/*
 * Half Luck - native Wii port, host side.
 *
 * - VI/GX at 640x480, progressive when the console is set to it, 16:9 aware
 * - user's ROM loaded from SD/USB into MEM2 and verified (SHA-1, NTSC-U)
 * - GX test scene drawn from a precompiled display list with indexed vertex
 *   arrays (vertex cache) - the path the game renderer will use
 * - self-test: EFB copied to a BMP on SD, log on SD, then power-off
 */
#include <gccore.h>
#include <wiiuse/wpad.h>
#include <ogc/lwp_watchdog.h>
#include <fat.h>
#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "log.h"
#include "../ultra/host_input.h"
extern char wii_app_dir[96];
const char *app_path(const char *name);
#include "sha1.h"
#include "wii_mem.h"
#include "ultratest.h"
#include "n64gfx.h"
#include "dam_world.h"
#include "texture_pack.h"
extern void (*shim_vi_swap_hook)(u32 phys);
#include <tuxedo/ppc/exception.h>

void wii_game_start(void);
extern void (*shim_gfx_task_hook)(void *t);
extern void (*shim_audio_task_hook)(void *t);
static volatile u32 gfx_tasks, audio_tasks;
static volatile int game_running;
static volatile int capture_req;
u32 wii_level_frame;
static int capture_no;
static int efb_capture_bmp(const char *path);
static u64 gfx_cpu_ticks, gfx_cpu_max, gfx_max_decode; /* renderer CPU time (DL walk + GX submit) */
static u32 gfx_max_newtex;
static int gx_scheduler_ready;
static volatile unsigned gfx_phase;
static volatile u32 gfx_completed;
static void game_gfx_task(void *t)
{
    u64 t0 = gettime(), dt, d0 = n64gfx_stats.decode_ticks, h0 = n64gfx_stats.hook_ticks;
    u32 n0 = n64gfx_stats.tex_decodes;
    if (!gx_scheduler_ready) {
        /* GX_Init ran on the host. The game scheduler now owns the FIFO. */
        GX_SetCurrentGXThread();
        gx_scheduler_ready = 1;
        log_printf("gx: FIFO owner moved to game scheduler\n");
    }
    gfx_tasks++;
    gfx_phase = 1;
    {
        /* strafe test: the game's world-to-screen camera at the start of each frame */
        extern int wii_cam_debug;
        extern float *camGetWorldToScreenMtxf(void);
        extern float *currentPlayerGetViewToWorldMtxf(void);
        extern int bossGetStageNum(void);
        if (wii_cam_debug && bossGetStageNum() == 33) {
            float *m = camGetWorldToScreenMtxf(), *v = currentPlayerGetViewToWorldMtxf();
            if (m && v)
                log_printf("camf %u: fwd %d %d %d eye %d %d %d w2s %d %d %d\n", (unsigned)gfx_tasks,
                           (int)(v[8] * 1000), (int)(v[9] * 1000), (int)(v[10] * 1000),
                           (int)v[12], (int)v[13], (int)v[14],
                           (int)(m[2] * 1000), (int)(m[6] * 1000), (int)(m[10] * 1000));
            { extern void wii_log_room_state(void); wii_log_room_state(); }
        }
    }
    campaign_world_sync();
    n64gfx_run_task(((u32 *)t)[12]); /* OSTask.t.data_ptr */
    campaign_world_end_task();
    gfx_completed++;
    gfx_phase = 0;
    dt = gettime() - t0 - (n64gfx_stats.hook_ticks - h0);
    gfx_cpu_ticks += dt;
    if (dt > gfx_cpu_max) {
        gfx_cpu_max = dt;
        gfx_max_decode = n64gfx_stats.decode_ticks - d0;
        gfx_max_newtex = n64gfx_stats.tex_decodes - n0;
    }
}
static void game_vi_swap(u32 cfb)
{
    gfx_phase = 2;
    n64gfx_swap(cfb);
    gfx_phase = 0;
}
static void game_frame_done(void)
{
    if (capture_req) {
        char path[128];
        capture_req--;
        extern int bossGetStageNum(void);
        snprintf(path, sizeof(path), "%s/level-%d-%03d.bmp",
                 wii_app_dir, bossGetStageNum(), ++capture_no);
        efb_capture_bmp(path);
        log_printf("capture t%u %s (gfx: %u tris %u rects %u batches, tex %u new %u hit, %u unknown ops)\n", (unsigned)n64gfx_stats.tasks, path,
                   (unsigned)n64gfx_stats.tris, (unsigned)n64gfx_stats.rects, (unsigned)n64gfx_stats.batches,
                   (unsigned)n64gfx_stats.tex_decodes, (unsigned)n64gfx_stats.tex_hits,
                   (unsigned)n64gfx_stats.unknown_ops);
    }
}
static void count_audio(void *t) { audio_tasks++; }
static int sd_mounted;
static volatile int panic_seen;
static void park_thread(void)
{
    for (;;) LWP_SuspendThread(LWP_GetSelf());
}
void shim_dump_threads(void (*out)(const char *fmt, ...));
u32 shim_vi_retrace_count(void);
static volatile u32 host_frames;


/* autotest input script (port 1): walk through the menus into a mission */
typedef struct { u16 button; s8 stick_x, stick_y; u8 pad[2]; } TestPad; /* = OSContPad */
extern void (*shim_input_hook)(void *p0);
/* level tour (autotest file contains "levels"): every solo level in order */
int wii_start_level;
int wii_test_multiplayer;
#include "remaster_music.h"
#include "remaster_sfx.h"

static int portrait_test, intro_test, intro_cast_test, intro_test_done, intro_demo_video, bot_video;
static int head_cam;   /* "headcam<stage>": frames of the level intro, no input */
int wii_test_intro_replay = -1;
static u32 portrait_open;

unsigned wii_test_gc_buttons(int channel, unsigned buttons)
{
    unsigned elapsed = host_frames - portrait_open;
    if (channel == 0 && portrait_open &&
        ((elapsed >= 60 && elapsed < 90) || (elapsed >= 130 && elapsed < 159)))
        return buttons | PAD_TRIGGER_Z;
    return buttons;
}
extern void (*shim_mp_input_hook)(void *, int);
static int tour_glass, tour_switch, tour_fire, tour_props, tour_smg, tour_watch, tour_tv, tour_watch_classic;
static int tour_cuffs, watch_test_cuff = -1;
static int tour_geometry, tour_geometry_classic, tour_strafe;

int wii_test_watch_cuff(void)
{
    return watch_test_cuff;
}

void wii_capture_watch_page(int ready)
{
    static int stage_captured = -1;
    static int raise_frames, captured, capture_hd;
    extern int bossGetStageNum(void);
    int stage = bossGetStageNum();
    if (!tour_watch) return;
    if (stage != stage_captured || (tour_cuffs && capture_hd != wii_hd_assets_enabled)) {
        stage_captured = stage;
        capture_hd = wii_hd_assets_enabled;
        raise_frames = captured = 0;
        if (tour_cuffs) log_printf("autotest: watch stage %d switch %d HD %d\n",
                                  stage, watch_test_cuff + 4, capture_hd);
    }
    if (ready && !captured) {
        captured = 1;
        capture_req = 3;
    } else if (raise_frames < 64) {
        raise_frames++;
        if (raise_frames == (tour_cuffs ? 56 : 14)) capture_req = 3;
    }
}
static int tour, tour_done, tour_first, tour_limit = 20, tour_retry, cam_offset, tour_last_pad = -1;
static const int tour_levels[] = {33, 34, 35, 36, 9, 20, 26, 43, 27, 22, 24, 29, 30, 25, 37, 23, 39, 41, 28, 32};
static void multiplayer_test_input(void *pv, int port)
{
    TestPad *pad = pv;
    extern int getPlayerCount(void);
    if (getPlayerCount() != wii_test_multiplayer || port >= wii_test_multiplayer) return;
    static int input_seen;
    unsigned tick = host_frames;
    if (tick >= 140 && !(input_seen & (1 << port))) {
        input_seen |= 1 << port;
        log_printf("multiplayer test: port %d of %d active\n", port + 1, wii_test_multiplayer);
    }
    if (tick > 160) {
        pad->stick_y = 32 + 5 * port;
        pad->stick_x = (tick / 90 + port) % 2 ? 18 : -18;
        if ((tick + 17 * port) % 120 > 112) pad->button |= 0x2000;
    }
    if (port == 0 && (tick == 190 || tick == 260 || tick == 420 || tick == 515))
        capture_req = 1;
    static unsigned last_toggle;
    if (port == 0 && (tick == 325 || tick == 470) && tick != last_toggle) {
        last_toggle = tick;
        wii_graphics_request_toggle();
    }
}

static void intro_test_input(TestPad *pad)
{
    extern int current_menu;
    static int previous = -1;
    extern int bossGetStageNum(void);
    extern int g_MenuTimer;
    static unsigned entered, last_capture, demo_entered, cast_capture;
    unsigned tick = host_frames;
    int stage = bossGetStageNum();
    if (intro_cast_test && stage > 0 && stage < 90) {
        if (!demo_entered) {
            demo_entered = tick;
            log_printf("intro test: demo stage %d\n", stage);
        }
        unsigned demo_elapsed = tick - demo_entered;
        if ((demo_elapsed == 75 || demo_elapsed == 125 || demo_elapsed == 175 ||
             demo_elapsed == 345 || demo_elapsed == 520) && last_capture != tick) {
            last_capture = tick;
            capture_req = 1;
            log_printf("intro test: demo frame %u\n", demo_elapsed);
        }
        /* "introcastNvid": record the attract demo, flipping HD/N64 every 6 s */
        if (intro_demo_video) {
            static unsigned last_flip;
            if (demo_elapsed >= 240 && demo_elapsed % 360 == 240 && last_flip != tick) {
                last_flip = tick;
                wii_graphics_request_toggle();
            }
            if (demo_elapsed >= 2100) intro_test_done = 1;
            return;
        }
        if (demo_elapsed >= 900) intro_test_done = 1;
        return;
    }
    if (previous != current_menu) {
        previous = current_menu;
        entered = tick;
        log_printf("intro test: menu %d\n", current_menu);
    }
    unsigned elapsed = tick - entered;
    int take = 0;
    switch (current_menu) {
    case 0:
        if (elapsed >= 45 && elapsed % 30 < 4) pad->button |= 0x1000;
        break;
    case 1:
        take = elapsed == 36 || elapsed == 90 || elapsed == 140;
        break;
    case 2:
        take = elapsed == 19 || elapsed == 36 || elapsed == 65 ||
               elapsed == 110 || elapsed == 182 || elapsed == 236;
        break;
    case 3:
        take = elapsed == 36 || elapsed == 120 || elapsed == 200 ||
               elapsed == 315 || elapsed == 420 || elapsed == 500 || elapsed == 560 ||
               elapsed == 620 || elapsed == 690 || elapsed == 760 || elapsed == 830 || elapsed == 900;
        break;
    case 4:
        take = elapsed == 12 || elapsed == 26 || elapsed == 45 || elapsed == 73;
        if (!intro_cast_test && elapsed >= 94 && elapsed % 24 < 4) pad->button |= 0x8000;
        break;
    case 5:
        take = elapsed == 25;
        if (!intro_cast_test && elapsed >= 56) intro_test_done = 1;
        break;
    case 24:
        if (intro_cast_test && g_MenuTimer >= 95 && !cast_capture) {
            take = 1;
            cast_capture = tick;
        } else if (intro_cast_test && cast_capture && g_MenuTimer < 12) {
            cast_capture = 0;
        }
        break;
    }
    if (take && last_capture != tick) {
        last_capture = tick;
        log_printf("intro test: frame menu %d tick %u\n", current_menu, elapsed);
        capture_req = 1;
    }
}

static void portrait_test_input(TestPad *pad)
{
    extern int current_menu;
    extern float cursor_h_pos, cursor_v_pos;
    extern int get_selected_num_players(void);
    static int previous = -1;
    static u32 entered;
    u32 tick = host_frames;
    if (current_menu != previous) {
        previous = current_menu;
        entered = tick;
        log_printf("portrait test: menu %d\n", current_menu);
    }
    u32 elapsed = tick - entered;
    if (current_menu == 15) {
        if (!portrait_open) {
            portrait_open = tick;
            log_printf("portrait test: opened with %d players\n", get_selected_num_players());
        }
        if (elapsed >= 37 && elapsed < 41) pad->button |= 0x0100; /* next portrait */
        if (elapsed == 25 || elapsed == 53 || elapsed == 107 || elapsed == 180)
            capture_req = 1;
        if (elapsed >= 200 && elapsed < 204) pad->button |= 0x8000; /* confirm */
        if (elapsed == 228) capture_req = 1;
        return;
    }
    if (current_menu == 6) {
        cursor_h_pos = 220.0f;
        cursor_v_pos = 253.0f;
    } else if (current_menu == 14) {
        cursor_h_pos = 220.0f;
        cursor_v_pos = 230.0f;
    }
    if (elapsed >= 25 && elapsed % 45 < 4)
        pad->button |= current_menu < 5 ? 0x1000 : 0x8000;
}

static void autotest_input(void *pv)
{
    extern int bossGetStageNum(void);
    TestPad *p = pv;
    if (intro_test) {
        intro_test_input(p);
        return;
    }
    if (portrait_test) {
        portrait_test_input(p);
        return;
    }
    int stage = bossGetStageNum();
    u32 f = host_frames;
    static u32 level_frame;
    extern u32 wii_level_frame;
    if (stage >= 0 && stage < 90) {  /* a real stage, not LEVELID_TITLE/menus */
        static int last_stage = -1;
        if (stage != last_stage) { level_frame = 0; last_stage = stage; }
        /* in a level: no menu buttons, walk and look around (C-up) */
        if (!level_frame) {
            extern int lvlGetSelectedDifficulty(void);
            level_frame = f;
            wii_level_frame = f;
            log_printf("autotest: stage %d difficulty %d\n", stage, lvlGetSelectedDifficulty());
        }
        f -= level_frame;
        if (head_cam) {
            if (f % 6 == 0 && f < 60 * 22) capture_req = 1;
            if (f >= 60 * 22) tour_done = 1;
            return;
        }
        if (tour_smg && f == 300) {
            extern int wii_give_item(int);
            extern int currentPlayerEquipWeaponWrapper(int, int);
            const int smg = 7; /* item id of the first submachine gun */
            wii_give_item(smg);
            currentPlayerEquipWeaponWrapper(0, smg);
        }
        if (tour) {
            static int tour_i = -1;
            if (tour_i < 0) tour_i = tour_first;
            extern void bossSetLoadedStage(int stage);
            static int checked_stage = -1;
            if (checked_stage != stage && (checked_stage = stage, stage != tour_levels[tour_i])) {
                /* the previous mission ended early (menus picked another level): move on */
                log_printf("autotest: level %d ended early, menus chose %d\n", tour_levels[tour_i], stage);
                if (!tour_retry) {
                    /* once more, skipping the spot that ended the mission (e.g. an exit pad) */
                    extern int wii_cam_skip_pad;
                    wii_cam_skip_pad = tour_last_pad;
                    log_printf("autotest: retry without pad %d\n", tour_last_pad);
                    tour_retry = 1;
                    cam_offset = 0;
                    bossSetLoadedStage(tour_levels[tour_i]);
                } else if (++tour_i < tour_limit) {
                    tour_retry = 0; cam_offset = 0;
                    { extern int wii_cam_skip_pad; wii_cam_skip_pad = -1; }
                    bossSetLoadedStage(tour_levels[tour_i]);
                } else tour_done = 1;
                return;
            }
            if (tour_strafe) {
                /* Dam wall strafe test ("levelsstrafe", "levelsstraf64" = N64 mode):
                 * walk along the top of the dam from the west end while strafing
                 * left/right, bursts of 4 consecutive frames to catch flicker */
                extern int wiiCamPlace(int, int, float);
                extern void wiiCamKeepAlive(void);
                wiiCamKeepAlive();
                if ((f >= 120 && f < 124) || (f >= 180 && f < 184)) p->button |= 0x1000;
                if (tour_strafe == 2 && f == 1490 && wii_hd_assets_enabled) wii_graphics_request_toggle();
                { extern int wii_cam_debug; wii_cam_debug = 1; }
                if (tour_strafe >= 3) {
                    /* lake test ("levelslake"): from the dam towards the lake and away,
                     * HD then N64 */
                    static const float lake_heading[] = {0, 180, 270, 0, 180, 270};
                    static const float lakeup_heading[] = {0, 45, 90, 180, 270, 315};
                    if (f >= 1500 && f < 1500 + 6 * 60) {
                        u32 t = f - 1500, k = t / 60;
                        if (tour_strafe == 4) {
                            /* "levelslakeup": same views, looking up (C-up held) */
                            extern void wiiCamPitch(float);
                            if (t % 60 >= 12) wiiCamPitch(40.0f);
                        } else if (k == 3 && t % 60 == 0 && wii_hd_assets_enabled) wii_graphics_request_toggle();
                        if (t % 60 == 10) log_printf("lake: view %u pad %d HD %d\n", (unsigned)k,
                                                     wiiCamPlace(56, 205, (tour_strafe == 4 ? lakeup_heading : lake_heading)[k]), wii_hd_assets_enabled);
                        if (t % 60 == 50) capture_req = 1;
                    }
                    if (f >= 1500 + 6 * 60) tour_done = 1;
                    return;
                }
                if (f == 1530) capture_req = 1;
                if (f == 1500) log_printf("strafe: pad %d HD %d\n", wiiCamPlace(56, 205, 90.0f), wii_hd_assets_enabled);
                if (f > 1560 && f < 1560 + 2600) {
                    u32 t = f - 1560;
                    p->stick_y = 40;
                    if (t == 1300) { extern void wiiCamTurn(float); wiiCamTurn(180.0f); }
                    p->button |= ((t / 50) & 1) ? 0x0002 : 0x0001;   /* C-left / C-right strafe */
                    if ((t >= 600 && t < 1200) || t >= 1900) p->stick_x = ((t / 40) & 1) ? 30 : -30;
                    if (t % 45 == 0) capture_req = 4;
                    if (t % 45 < 5) {
                        extern float *wii_player_position(void);
                        float *pp = wii_player_position();
                        if (pp) log_printf("strafe: t %u host %u pos %d %d %d\n", (unsigned)t, (unsigned)host_frames, (int)(pp[0] * 10), (int)(pp[1] * 10), (int)(pp[2] * 10));
                    }
                }
                if (f >= 1560 + 2600) tour_done = 1;
                return;
            }
            if (tour_geometry_classic && f == 300 && wii_hd_assets_enabled) wii_graphics_request_toggle();
            if (tour_cuffs) {
                watch_test_cuff = tour_i - tour_first;
            }
            if ((f >= 120 && f < 124) || (!tour_watch && f >= 180 && f < 184)) p->button |= 0x1000;
            if (tour_watch) {
                if (tour_watch_classic && f == 300 && wii_hd_assets_enabled) wii_graphics_request_toggle();
                if (f >= 350 && f < 354) p->button |= 0x1000;
                if (f == 450) capture_req = 1;
                if (f >= 600 && f < 604) p->button |= 0x1000;
            }
            if (tour_geometry && f >= 500) {
                extern int wiiCamPlace(int, int, float);
                extern void wiiCamKeepAlive(void);
                int local = f - 500;
                unsigned view = local / 180, phase = local % 180;
                static const int dam_pads[] = {57, 54, 47};
                static const float dam_heading[] = {105, 69, 54};
                static const int facility_pads[] = {150, 153, 138};
                static const float facility_heading[] = {0, 0, 325};
                wiiCamKeepAlive();
                if (view < 3) {
                    if (phase == 0) {
                        int pad = stage == 33 ? wiiCamPlace(dam_pads[view], 205, dam_heading[view])
                                              : wiiCamPlace(facility_pads[view], 157, facility_heading[view]);
                        log_printf("geometry: stage %d view %u pad %d HD %u\n",
                                   stage, view, pad, wii_hd_assets_enabled);
                    }
                    if (phase > 25 && phase < 151) p->stick_y = 32;
                    if (phase >= 32 && phase <= 152 && phase % 12 == 8) capture_req = 1;
                }
            }
            if (!tour_cuffs && !tour_geometry && f >= 60 * 9 && f < 60 * 18) {
                extern int wiiCamPlace(int k, int n, float theta);
                extern void wiiCamKeepAlive(void);
                int local = f - 60 * 9;
                unsigned view = local / 180;
                wiiCamKeepAlive();
                if (local % 180 == 0) {
                    static const int window_waypoint[] = {33, 191, 165};
                    static const float window_heading[] = {112.0f, 245.0f, 201.0f};
                    static const int runway_waypoint[] = {7, 4, 10};
                    static const float runway_heading[] = {325.0f, 352.0f, 103.0f};
                    static const int surface_waypoint[] = {75, 39, 3};
                    static const float surface_heading[] = {0.0f, 119.0f, 10.0f};
                    static const int tv_waypoint[] = {31, 31, 32};
                    static const float tv_heading[] = {106.0f, 60.0f, 72.0f};
                    static const int bunker_waypoint[] = {8, 28, 39};
                    static const float bunker_heading[] = {12.0f, 225.0f, 115.0f};
                    static const int silo_waypoint[] = {4, 29, 46};
                    static const float silo_heading[] = {113.0f, 281.0f, 105.0f};
                    int pad;
                    if (tour_glass && stage == 33)
                        pad = wiiCamPlace(window_waypoint[view], 205, window_heading[view]);
                    else if (tour_props && stage == 35)
                        pad = wiiCamPlace(runway_waypoint[view], 73, runway_heading[view]);
                    else if (tour_props && stage == 36)
                        pad = wiiCamPlace(surface_waypoint[view], 251, surface_heading[view]);
                    else if (tour_tv && stage == 9)
                        pad = wiiCamPlace(tv_waypoint[view], 45, tv_heading[view]);
                    else if (tour_props && stage == 9)
                        pad = wiiCamPlace(bunker_waypoint[view], 45, bunker_heading[view]);
                    else if (tour_props && stage == 20)
                        pad = wiiCamPlace(silo_waypoint[view], 122, silo_heading[view]);
                    else
                        pad = wiiCamPlace(view + cam_offset, 3, -1.0f);
                    tour_last_pad = pad;
                    log_printf("cam: stage %d view %u pad %d\n", stage, view+1, pad);
                }
                if (tour_glass && stage == 33) {
                    if (local % 180 == 45 || local % 180 == 145) capture_req = 1;
                    if (local % 180 >= 68 && local % 180 < 95) p->button |= 0x2000;
                } else if (tour_switch) {
                    unsigned phase = (unsigned)local % 180;
                    if (phase == 35 || phase == 94 || phase == 155) capture_req = 1;
                    if (phase == 57 || phase == 118) wii_graphics_request_toggle();
                } else if (tour_fire) {
                    unsigned phase = (unsigned)local % 180;
                    if (phase >= 66 && phase < 99 && phase % 7 < 2) p->button |= 0x2000;
                    if (phase == 79) capture_req = 10;
                } else if (tour_tv && stage == 9) {
                    if (local % 180 == 45 || local % 180 == 135) capture_req = 1;
                } else if (local % 180 == 90) capture_req = 1;
            }
            if (f >= 60 * 18) {
                tour_retry = 0; cam_offset = 0;
                { extern int wii_cam_skip_pad; wii_cam_skip_pad = -1; }
                if (++tour_i < tour_limit) {
                    log_printf("autotest: tour -> level %d\n", tour_levels[tour_i]);
                    bossSetLoadedStage(tour_levels[tour_i]);
                } else tour_done = 1;
            }
            return; /* no walking bot: the camera tour places the player */
        } else {
        if (f < 60 * 22) return;                /* intro swirl: no control yet */
        f -= 60 * 22;
        }
        {
            /* simple bot: walk forward, turn away when stuck against a wall,
             * fire in short bursts (auto-aim is on at Agent), glance up at the sky now and then */
            extern float *wii_player_position(void);
            static float lastx, lastz;
            static u32 turn_until, turn_dir;
            float *pos = wii_player_position();
            if (f % 45 == 0 && pos) {
                float dx = pos[0] - lastx, dz = pos[2] - lastz;
                if (f > 0 && dx * dx + dz * dz < 20.0f * 20.0f && f >= turn_until) {
                    turn_until = f + 35;          /* ~100 degrees */
                    turn_dir ^= 1;
                }
                lastx = pos[0];
                lastz = pos[2];
            }
            extern int wiiBotNavigate(int *sx, int *sy);
            int sx = 0, sy = 0;
            if (wiiBotNavigate(&sx, &sy)) {
                p->stick_x = sx;
                p->stick_y = sy;
            } else if (f < turn_until) {
                p->stick_x = turn_dir ? 80 : -80;
                p->stick_y = 10;
            } else {
                p->stick_y = 70;
                p->stick_x = ((f / 200) & 1) ? 12 : -12; /* gentle weave */
            }
            if (f % 90 < 12) p->button |= 0x2000;   /* Z: fire */
            if (bot_video && f % 360 == 300) wii_graphics_request_toggle();
            {
                u32 c = f % 900;                      /* GE look is inverted by default */
                if (c >= 600 && c < 640) p->button |= 0x0004;      /* C-down: look up */
                else if (c >= 720 && c < 760) p->button |= 0x0008; /* C-up: back to level */
            }
        }
        return;
    }
    level_frame = 0;
    {
        extern int current_menu;
        static u32 diff_frame;
        if (current_menu == 8 /* MENU_DIFFICULTY */) {
            /* steer the cursor to the top row (Agent), then confirm with A */
            if (!diff_frame) diff_frame = f;
            if (f - diff_frame < 90) p->stick_y = 80;
            else if (f - diff_frame >= 100 && f - diff_frame < 104) p->button |= 0x8000;
            return;
        }
        diff_frame = 0;
    }
    if (f >= 60 * 20) {
        u32 ph = f % 120;
        if (ph < 4) p->button |= 0x1000;        /* START */
        else if (ph >= 60 && ph < 64) p->button |= 0x8000; /* A */
    }
}

/* Watchdog above every game thread: proves interrupts and scheduling are alive
 * and records where the game is, even if the host loop is starved. */
static u8 wd_stack[16 * 1024] ATTRIBUTE_ALIGN(32);
static void *watchdog(void *arg)
{
    int n = 0;
    for (;;) {
        usleep(100 * 1000);
        n++;
        if ((n % 5) == 0) {
            extern void n64audio_stats(u32 *, u32 *, u32 *);
            u32 ac, au, af;
            n64audio_stats(&ac, &au, &af);
            log_printf("audio: %u cmds, %u underrun frames, ring %u\n", (unsigned)ac, (unsigned)au, (unsigned)af);
        }
        if ((n % 10) == 0 && game_running) {
            /* graphics stalled for 3 s while the game is running: dump threads once */
            static u32 last_g, same, dumped;
            if (gfx_tasks == last_g) same++; else same = 0;
            last_g = gfx_tasks;
            if (same == 3 && dumped++ < 2) {
                log_printf("wd: no gfx task for 3 s, threads:\n");
                shim_dump_threads(log_printf);
                { extern void shim_vi_dump(void (*)(const char *, ...)); shim_vi_dump(log_printf); }
            }
        }
        if ((n % 5) == 0) log_printf("wd %d: vi %u host frames %u gfx %u audio %u\n", n, (unsigned)shim_vi_retrace_count(),
                   (unsigned)host_frames, (unsigned)gfx_tasks, (unsigned)audio_tasks);
        if ((n % 50) == 0) {
            static u32 last_tasks;
            u32 nt = gfx_tasks - last_tasks;
            log_printf("perf: fps %d.%d, renderer %d.%d ms/frame, %u gfx tasks/5s, renderer avg %u us max %u us per task; per task: bind %u us (decode %u us)\n", n64gfx_stats.fps_x10 / 10, n64gfx_stats.fps_x10 % 10, n64gfx_stats.rms_x10 / 10, n64gfx_stats.rms_x10 % 10, (unsigned)nt,
                       nt ? (unsigned)(ticks_to_microsecs(gfx_cpu_ticks) / nt) : 0, (unsigned)ticks_to_microsecs(gfx_cpu_max),
                       nt ? (unsigned)(ticks_to_microsecs(n64gfx_stats.bind_ticks) / nt) : 0,
                       nt ? (unsigned)(ticks_to_microsecs(n64gfx_stats.decode_ticks) / nt) : 0);
            log_printf("perf:   slowest task: decode %u us for %u new textures\n", (unsigned)ticks_to_microsecs(gfx_max_decode), (unsigned)gfx_max_newtex);
            log_printf("perf:   per task: load %u us, rect %u us\n",
                       nt ? (unsigned)(ticks_to_microsecs(n64gfx_stats.load_ticks) / nt) : 0,
                       nt ? (unsigned)(ticks_to_microsecs(n64gfx_stats.rect_ticks) / nt) : 0);
            n64gfx_stats.load_ticks = n64gfx_stats.rect_ticks = 0;
            log_printf("perf:   per task: tri %u us (incl state+flush), vtx %u us, state %u us (incl bind), flush %u us\n",
                       nt ? (unsigned)(ticks_to_microsecs(n64gfx_stats.tri_ticks) / nt) : 0,
                       nt ? (unsigned)(ticks_to_microsecs(n64gfx_stats.vtx_ticks) / nt) : 0,
                       nt ? (unsigned)(ticks_to_microsecs(n64gfx_stats.state_ticks) / nt) : 0,
                       nt ? (unsigned)(ticks_to_microsecs(n64gfx_stats.flush_ticks) / nt) : 0);
            n64gfx_stats.vtx_ticks = n64gfx_stats.state_ticks = n64gfx_stats.flush_ticks = n64gfx_stats.tri_ticks = 0;
            n64gfx_stats.bind_ticks = n64gfx_stats.decode_ticks = 0;
            if (gx_scheduler_ready) {
                extern u32 n64gfx_tc_resets(void);
                log_printf("perf: GX FIFO overflows %u, completed %u, tex cache resets %u, phase %s\n",
                           (unsigned)GX_GetOverflowCount(), (unsigned)gfx_completed, (unsigned)n64gfx_tc_resets(),
                           gfx_phase == 1 ? "render" : gfx_phase == 2 ? "swap" : "idle");
            }
            last_tasks = gfx_tasks;
            gfx_cpu_ticks = gfx_cpu_max = 0;
        }
        if (sd_mounted && ((n % 10) == 0 || panic_seen)) log_flush(app_path("halfluck.log")); /* once a second */
        if (panic_seen) { log_freeze(); SYS_ResetSystem(SYS_POWEROFF, 0, 0); }
    }
    return NULL;
}

/* Crash report: registers + stack back-chain to the log on SD, then power off
 * so an unattended Dolphin run ends. Symbolize with powerpc-eabi-addr2line. */
static void on_panic(unsigned exid, PPCContext *ctx)
{
    u32 *sp = (u32 *)ctx->gpr[1];
    u32 dar, dsisr;
    int i;
    __asm__ volatile("mfdar %0" : "=r"(dar));
    __asm__ volatile("mfdsisr %0" : "=r"(dsisr));
    log_printf("\n*** EXCEPTION %u: pc %08x lr %08x msr %08x dar %08x dsisr %08x\n", exid,
               (unsigned)ctx->pc, (unsigned)ctx->lr, (unsigned)ctx->msr, (unsigned)dar, (unsigned)dsisr);
    for (i = 0; i < 32; i += 4)
        log_printf("r%-2d %08x %08x %08x %08x\n", i, (unsigned)ctx->gpr[i], (unsigned)ctx->gpr[i + 1],
                   (unsigned)ctx->gpr[i + 2], (unsigned)ctx->gpr[i + 3]);
    log_printf("backtrace:");
    for (i = 0; i < 16 && sp && ((u32)sp & 3) == 0 && (u32)sp >= 0x80000000u && (u32)sp < 0x94000000u; i++) {
        log_printf(" %08x", (unsigned)sp[1]);
        sp = (u32 *)sp[0];
    }
    log_printf("\n");
    /* Do not touch SD from exception context: park the faulting thread and
     * let the watchdog thread flush the log and power off. */
    {
        extern u32 ptr_animation_table;
        extern u32 g_mempPools[];
        log_printf("ptr_animation_table %08x pools:", (unsigned)ptr_animation_table);
        for (i = 0; i < 20; i++) log_printf(" %08x", (unsigned)g_mempPools[i]);
        log_printf("\n");
        {
            extern u32 dword_CODE_bss_8006958C, dword_CODE_bss_80069588;
            extern u32 wii_logo_dl(void);
            extern u32 *chrModelInstance, *gunModelInstance;
            u8 *bg = (u8 *)dword_CODE_bss_80069588;
            log_printf("bgimg %08x rle %08x (w %u h %u) logoDL %08x chr %08x obj %08x gun %08x obj %08x\n",
                       (unsigned)dword_CODE_bss_8006958C, (unsigned)dword_CODE_bss_80069588,
                       bg ? *(u16 *)bg : 0, bg ? *(u16 *)(bg + 2) : 0, (unsigned)wii_logo_dl(),
                       (unsigned)chrModelInstance, chrModelInstance ? (unsigned)chrModelInstance[2] : 0,
                       (unsigned)gunModelInstance, gunModelInstance ? (unsigned)gunModelInstance[2] : 0);
            {
                extern s32 intro_character_index, intro_char_table[], num_male_heads, num_female_heads;
                log_printf("cast idx %d body %d head %d nm %d nf %d\n", (int)intro_character_index,
                           (int)intro_char_table[intro_character_index * 5], (int)intro_char_table[intro_character_index * 5 + 1],
                           (int)num_male_heads, (int)num_female_heads);
            }
            {
                extern u32 *gunbarrelgfxListPointer;
                u32 *g = gunbarrelgfxListPointer;
                log_printf("gbl %08x:", (unsigned)g);
                for (i = 0; g && i < 66; i++) log_printf(" %08x", (unsigned)g[i]);
                log_printf("\n");
            }
        }
    }
    panic_seen = 1;
    ctx->pc = (u32)park_thread;
    ctx->msr |= 0x8000; /* EE on */
}

void shim_set_rom(const u8 *rom, u32 size);

/* folder the game runs from (SD or USB): saves, log, settings live there */
char wii_app_dir[96] = "sd:/apps/halfluck";
const char *app_path(const char *name)
{
    static char buf[4][160];
    static int k;
    char *b = buf[k++ & 3];
    snprintf(b, sizeof(buf[0]), "%s/%s", wii_app_dir, name);
    return b;
}
static void pick_app_dir(int argc, char **argv)
{
    static const char *cand[] = {"sd:/apps/halfluck", "usb:/apps/halfluck"};
    unsigned i;
    if (argc > 0 && argv && argv[0] && strstr(argv[0], ":/")) {
        char *sl;
        strncpy(wii_app_dir, argv[0], sizeof(wii_app_dir) - 1);
        sl = strrchr(wii_app_dir, '/');
        if (sl) *sl = 0;
        if (strncmp(wii_app_dir, "usb1:", 5) == 0) memmove(wii_app_dir + 3, wii_app_dir + 4, strlen(wii_app_dir + 4) + 1);
        return;
    }
    for (i = 0; i < sizeof(cand) / sizeof(cand[0]); i++) {
        char p[128];
        FILE *f;
        snprintf(p, sizeof(p), "%s/rom.z64", cand[i]);
        f = fopen(p, "rb");
        if (!f) { snprintf(p, sizeof(p), "%s/baserom.u.z64", cand[i]); f = fopen(p, "rb"); }
        if (f) { fclose(f); strcpy(wii_app_dir, cand[i]); return; }
    }
}
#define FIFO_SIZE (1024 * 1024)
#define ROM_SIZE  (12 * 1024 * 1024)

static const char ROM_SHA1_U[] = "abe01e4aeb033b6c0836819f549c791b26cfde83";

static GXRModeObj *rmode;
static void *xfb[3];
static int cur_fb;
static int widescreen;
int wii_widescreen; /* read by the game: options.c get_screen_ratio */

/* ------------------------------------------------------------------ ROM */

typedef enum { ROM_MISSING, ROM_BADHASH, ROM_OK } rom_state_t;
static u8 *rom;
static u32 rom_size;

static void rom_to_z64(u8 *d, u32 n)
{
    u32 i;
    if (d[0] == 0x37 && d[1] == 0x80) { /* v64: 16-bit swapped */
        for (i = 0; i + 1 < n; i += 2) { u8 t = d[i]; d[i] = d[i + 1]; d[i + 1] = t; }
    } else if (d[0] == 0x40 && d[1] == 0x12) { /* n64: 32-bit little endian */
        for (i = 0; i + 3 < n; i += 4) {
            u8 a = d[i], b = d[i + 1];
            d[i] = d[i + 3]; d[i + 1] = d[i + 2]; d[i + 2] = b; d[i + 3] = a;
        }
    }
}

static rom_state_t rom_load(void)
{
    const char *paths[] = {app_path("rom.z64"), app_path("baserom.u.z64")};
    unsigned i;
    for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        FILE *f = fopen(paths[i], "rb");
        sha1_ctx c;
        u8 h[20];
        char hex[41];
        int j;
        long sz;
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz != ROM_SIZE) {
            log_printf("rom: %s has size %ld, expected %d\n", paths[i], sz, ROM_SIZE);
            fclose(f);
            continue;
        }
        if (!rom) rom = mem2_reserve(ROM_SIZE);
        if (!rom) { fclose(f); log_printf("rom: MEM2 reserve failed\n"); return ROM_MISSING; }
        rom_size = fread(rom, 1, ROM_SIZE, f);
        fclose(f);
        rom_to_z64(rom, rom_size);
        DCFlushRange(rom, rom_size);
        sha1_init(&c);
        sha1_update(&c, rom, rom_size);
        sha1_final(&c, h);
        for (j = 0; j < 20; j++) sprintf(hex + j * 2, "%02x", h[j]);
        log_printf("rom: %s @%p sha1 %s\n", paths[i], rom, hex);
        if (strcmp(hex, ROM_SHA1_U) == 0) {
            log_printf("rom: supported ROM (USA) verified\n");
            return ROM_OK;
        }
        log_printf("rom: unsupported ROM (only NTSC-U)\n");
        return ROM_BADHASH;
    }
    log_printf("rom: rom.z64 not found in %s\n", wii_app_dir);
    return ROM_MISSING;
}

/* ------------------------------------------------------------------- GX */

/* Test scene geometry: indexed arrays, so shared vertices hit the vertex cache. */
static s16 cube_pos[8 * 3] ATTRIBUTE_ALIGN(32) = {
    -64, -64, -64,  64, -64, -64,  64, 64, -64,  -64, 64, -64,
    -64, -64,  64,  64, -64,  64,  64, 64,  64,  -64, 64,  64,
};
static u8 cube_col[8 * 4] ATTRIBUTE_ALIGN(32) = {
    255, 0, 0, 255,   0, 255, 0, 255,   0, 0, 255, 255,   255, 255, 0, 255,
    255, 0, 255, 255, 0, 255, 255, 255, 255, 255, 255, 255, 64, 64, 64, 255,
};
static const u8 cube_quads[6][4] = {
    {0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4}, {3, 7, 6, 2}, {0, 4, 7, 3}, {1, 2, 6, 5},
};

static void *cube_dl;
static u32 cube_dl_size;

static void gx_build_display_list(void)
{
    const u32 cap = 512;
    int f, v;
    cube_dl = memalign(32, cap);
    memset(cube_dl, 0, cap);
    DCInvalidateRange(cube_dl, cap);
    GX_BeginDispList(cube_dl, cap);
    GX_Begin(GX_QUADS, GX_VTXFMT0, 24);
    for (f = 0; f < 6; f++)
        for (v = 0; v < 4; v++) {
            GX_Position1x8(cube_quads[f][v]);
            GX_Color1x8(cube_quads[f][v]);
        }
    GX_End();
    cube_dl_size = GX_EndDispList();
    log_printf("gx: cube display list %u bytes\n", cube_dl_size);
}

static void gx_init(void)
{
    void *fifo;
    Mtx44 proj;
    f32 aspect;

    VIDEO_Init();
    rmode = VIDEO_GetPreferredMode(NULL);
    widescreen = CONF_GetAspectRatio() == CONF_ASPECT_16_9;
    wii_widescreen = widescreen;
    VIDEO_Configure(rmode);

    for (unsigned i = 0; i < 3; i++) {
        xfb[i] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
        VIDEO_ClearFrameBuffer(rmode, xfb[i], COLOR_BLACK);
    }
    VIDEO_SetNextFramebuffer(xfb[0]);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (rmode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();

    fifo = memalign(32, FIFO_SIZE);
    memset(fifo, 0, FIFO_SIZE);
    GX_Init(fifo, FIFO_SIZE);

    GX_SetCopyClear((GXColor){0, 0, 0, 255}, GX_MAX_Z24);
    GX_SetViewport(0, 0, rmode->fbWidth, rmode->efbHeight, 0, 1);
    GX_SetDispCopyYScale(GX_GetYScaleFactor(rmode->efbHeight, rmode->xfbHeight));
    GX_SetScissor(0, 0, rmode->fbWidth, rmode->efbHeight);
    GX_SetDispCopySrc(0, 0, rmode->fbWidth, rmode->efbHeight);
    GX_SetDispCopyDst(rmode->fbWidth, rmode->xfbHeight);
    GX_SetCopyFilter(rmode->aa, rmode->sample_pattern,
                     (rmode->viTVMode & 3) != VI_PROGRESSIVE, rmode->vfilter);
    GX_SetFieldMode(rmode->field_rendering,
                    (rmode->viHeight == 2 * rmode->xfbHeight) ? GX_ENABLE : GX_DISABLE);
    GX_SetPixelFmt(rmode->aa ? GX_PF_RGB565_Z16 : GX_PF_RGB8_Z24, GX_ZC_LINEAR);
    GX_SetCullMode(GX_CULL_BACK);
    GX_CopyDisp(xfb[0], GX_TRUE);
    GX_SetDispCopyGamma(GX_GM_1_0);

    /* indexed vertex arrays: s16 positions, RGBA8 colours */
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_INDEX8);
    GX_SetVtxDesc(GX_VA_CLR0, GX_INDEX8);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_S16, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    DCFlushRange(cube_pos, sizeof(cube_pos));
    DCFlushRange(cube_col, sizeof(cube_col));
    GX_SetArray(GX_VA_POS, cube_pos, 3 * sizeof(s16));
    GX_SetArray(GX_VA_CLR0, cube_col, 4);
    GX_InvVtxCache();

    /* single TEV stage: vertex colour passthrough */
    GX_SetNumChans(1);
    GX_SetNumTexGens(0);
    GX_SetNumTevStages(1);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, 0, GX_DF_NONE, GX_AF_NONE);
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);

    aspect = widescreen ? 16.0f / 9.0f : 4.0f / 3.0f;
    guPerspective(proj, 60, aspect, 10.0f, 1000.0f);
    GX_LoadProjectionMtx(proj, GX_PERSPECTIVE);

    gx_build_display_list();

    log_printf("gx: VI width %u origin %u, FIFO %u KiB, 3 XFBs\n",
               rmode->viWidth, rmode->viXOrigin, FIFO_SIZE / 1024);
    log_printf("gx: mode %ux%u efb %u xfb %u %s, aa=%d, %s\n", rmode->fbWidth, rmode->efbHeight,
               rmode->efbHeight, rmode->xfbHeight,
               (rmode->viTVMode & 3) == VI_PROGRESSIVE ? "progressive" :
               (rmode->viTVMode & 3) == VI_NON_INTERLACE ? "double-strike" : "interlaced", rmode->aa,
               widescreen ? "16:9" : "4:3");
}

static void gx_draw_scene(float angle, GXColor clear)
{
    Mtx view, model, mv;
    guVector cam = {0, 0, 300}, up = {0, 1, 0}, look = {0, 0, 0};
    guVector ax = {0, 1, 0}, ax2 = {1, 0, 0};
    Mtx r2;

    GX_SetCopyClear(clear, GX_MAX_Z24);
    guLookAt(view, &cam, &up, &look);
    guMtxRotAxisDeg(model, &ax, angle);
    guMtxRotAxisDeg(r2, &ax2, angle * 0.7f);
    guMtxConcat(model, r2, model);
    guMtxConcat(view, model, mv);
    GX_LoadPosMtxImm(mv, GX_PNMTX0);
    GX_SetCurrentMtx(GX_PNMTX0);
    GX_CallDispList(cube_dl, cube_dl_size);
}

/* EFB -> RGBA8 texture -> BMP on SD: lets the test harness see the frame. */
static int efb_capture_bmp(const char *path)
{
    const u32 w = rmode->fbWidth, h = rmode->efbHeight;
    u32 size = GX_GetTexBufferSize(w, h, GX_TF_RGBA8, GX_FALSE, 0);
    u8 *tex = memalign(32, size);
    u8 *row;
    FILE *f;
    u32 x, y;
    u8 hdr[54] = {'B', 'M'};
    u32 rowbytes = w * 3, filesz = 54 + rowbytes * h;

    if (!tex) return -1;
    GX_SetTexCopySrc(0, 0, w, h);
    GX_SetTexCopyDst(w, h, GX_TF_RGBA8, GX_FALSE);
    DCInvalidateRange(tex, size);
    GX_CopyTex(tex, GX_FALSE);
    GX_PixModeSync();
    GX_DrawDone();
    DCInvalidateRange(tex, size);

    f = fopen(path, "wb");
    if (!f) { free(tex); return -1; }
#define LE32(o, v) do { hdr[o] = (v) & 255; hdr[o + 1] = ((v) >> 8) & 255; hdr[o + 2] = ((v) >> 16) & 255; hdr[o + 3] = ((v) >> 24) & 255; } while (0)
    LE32(2, filesz); LE32(10, 54); LE32(14, 40); LE32(18, w); LE32(22, h);
    hdr[26] = 1; hdr[28] = 24;
    fwrite(hdr, 1, 54, f);
    row = malloc(rowbytes);
    for (y = h; y-- > 0;) {
        for (x = 0; x < w; x++) {
            const u8 *blk = tex + ((y / 4) * (w / 4) + (x / 4)) * 64;
            u32 i = (y % 4) * 4 + (x % 4);
            row[x * 3 + 0] = blk[32 + i * 2 + 1]; /* B */
            row[x * 3 + 1] = blk[32 + i * 2];     /* G */
            row[x * 3 + 2] = blk[i * 2 + 1];      /* R */
        }
        fwrite(row, 1, rowbytes, f);
    }
    fclose(f);
    free(row);
    free(tex);
    return 0;
}

/* ----------------------------------------------------------------- main */

static volatile int power_pressed, reset_pressed;
static void on_power(void) { power_pressed = 1; }
static void on_reset(u32 irq, void *ctx) { reset_pressed = 1; }


int wii_all_cheats;
int wii_all_levels;
int main(int argc, char **argv)
{
    rom_state_t rs;
    int autotest = 0, frame = 0, sd_ok;
    float angle = 0;
    GXColor bg;
    u64 t0;

    PPCExcptCurPanicFn = on_panic;
    SYS_SetPowerCallback(on_power);
    SYS_SetResetCallback(on_reset);
    gx_init();
    PAD_Init();
    WPAD_Init();

    log_printf("halfluck stage1: MEM1 free %u KB, MEM2 free %u KB\n", mem1_free() / 1024,
               mem2_free() / 1024);
    sd_ok = fatInitDefault();
    sd_mounted = sd_ok;
    if (sd_ok) {
        extern void shim_set_eeprom_path(const char *path);
        pick_app_dir(argc, argv);
        shim_set_eeprom_path(app_path("halfluck.eep"));
        log_printf("ios: IOS%d v%d\n", (int)IOS_GetVersion(), (int)IOS_GetRevision());
        { extern void netlog_start(const char *); netlog_start(app_path("netlog")); }
        log_printf("app: map %s (argv0 %s)\n", wii_app_dir, argc > 0 && argv && argv[0] ? argv[0] : "-");
    }
    {
        extern s32 wii_min_frames;
        FILE *f = sd_ok ? fopen(app_path("30fps"), "rb") : NULL;
        wii_min_frames = 1; /* 60 fps; a "30fps" file caps at 30 */
        if (f) { fclose(f); wii_min_frames = 2; }
        if (sd_ok && (f = fopen(app_path("cheats"), "rb"))) { fclose(f); wii_all_cheats = 1; log_printf("cheats: all cheat-menu cheats unlocked (cheats file)\n"); }
        if (sd_ok && (f = fopen(app_path("alllevels"), "rb"))) { fclose(f); wii_all_levels = 1; log_printf("levels: every stage and difficulty open (alllevels file)\n"); }
        if (sd_ok && (f = fopen(app_path("fps"), "rb"))) { extern int n64gfx_show_fps; fclose(f); n64gfx_show_fps = 1; }
        log_printf("timing: max %d fps%s\n", wii_min_frames == 1 ? 60 : 30,
                   wii_min_frames == 2 ? " (bestand 30fps)" : "");
    }
    log_printf("fat: %s\n", sd_ok ? "mounted" : "no SD/USB");
    if (sd_ok) {
        extern int n64gfx_hd_audit;
        FILE *f = fopen(app_path("hd-audit"), "rb");
        if (f) {
            fclose(f);
            n64gfx_hd_audit = 1;
            log_printf("HD audit: tagged cartridge texture fallback highlighted\n");
        }
        f = fopen(app_path("autotest"), "rb");
        if (f) {
            char b[16] = {0};
            autotest = 1;
            fread(b, 1, sizeof(b) - 1, f);
            fclose(f);
            portrait_test = !strncmp(b, "portrait", 8);
            intro_test = !strncmp(b, "intro", 5);
            intro_cast_test = !strncmp(b, "introcast", 9);
            if (intro_cast_test) sscanf(b, "introcast%d", &wii_test_intro_replay);
            intro_demo_video = intro_cast_test && strstr(b, "vid") != NULL;
            int players, stage;
            /* "walkvid<stage>": walking bot in that stage, flipping HD/N64 every 6 s (demo videos) */
            if (sscanf(b, "headcam%d", &stage) == 1 && stage > 0 && stage < 60) { wii_start_level = stage; head_cam = 1; }
            if (sscanf(b, "walkvid%d", &stage) == 1 && stage > 0 && stage < 60) { wii_start_level = stage; bot_video = 1; }
            if (sscanf(b, "mp%d,%d", &players, &stage) == 2 && players >= 2 && players <= 4 &&
                stage >= 24 && stage <= 50) {
                wii_test_multiplayer = players;
                wii_start_level = stage;
                shim_mp_input_hook = multiplayer_test_input;
            } else if (strstr(b, "levels")) {
                extern int n64gfx_texlog;
                int first = 0, limit = 20;
                sscanf(b + 6, "%d,%d", &first, &limit);
                tour_limit = limit > first && limit <= 20 ? limit : 20;
                tour_glass = strstr(b, "glass") != NULL;
                tour_switch = strstr(b, "switch") != NULL;
                tour_fire = strstr(b, "fire") != NULL;
                tour_props = strstr(b, "obj") != NULL;
                tour_smg = strstr(b, "kl") != NULL;
                tour_watch_classic = strstr(b, "w64") != NULL;
                tour_cuffs = strstr(b, "cuff") != NULL;
                tour_geometry_classic = strstr(b, "g64") != NULL;
                tour_geometry = tour_geometry_classic || strstr(b, "geom") != NULL;
                if (tour_cuffs && tour_limit > first + 6) tour_limit = first + 6;
                tour_watch = tour_cuffs || tour_watch_classic || strstr(b, "watch") != NULL;
                tour_tv = strstr(b, "tv") != NULL;
                tour_strafe = strstr(b, "lakeup") ? 4 : strstr(b, "lake") ? 3 : strstr(b, "straf") ? (strstr(b, "f64") ? 2 : 1) : 0;
                n64gfx_texlog = strstr(b, "tex") != NULL; /* "levels<N>": start the tour at index N */
                tour = 1;
                tour_first = first > 0 && first < 20 ? first : 0;
                wii_start_level = tour_levels[tour_first];
                log_printf("autotest: level tour from %d\n", wii_start_level);
            }
        }
    }
    rs = rom_load();
    log_printf("MEM2 free after ROM: %u KB\n", mem2_free() / 1024);
    if (rs == ROM_OK) {
        shim_set_rom(rom, rom_size);
        if (autotest && ultra_selftest(rom, rom_size) != 0) rs = ROM_BADHASH; /* amber = shim failure */
    }
    if (sd_ok) log_flush(app_path("halfluck.log"));
    if (rs == ROM_OK) {
        n64gfx_init(rmode, xfb);
        if (sd_ok) {
            texture_pack_open(app_path("textures.gxt"));
            campaign_world_init(10*1024*1024);
            wii_music_init();
            wii_sfx_open(app_path("hdsfx.gwa"));
        }
        n64gfx_frame_hook = game_frame_done;
        shim_vi_swap_hook = game_vi_swap;
        game_running = 1;
        shim_gfx_task_hook = game_gfx_task;
        shim_audio_task_hook = count_audio;
        if (autotest && !wii_test_multiplayer) shim_input_hook = autotest_input;
        log_printf("game: starting mainproc\n");
        {
            lwp_t wd;
            LWP_CreateThread(&wd, watchdog, NULL, wd_stack, sizeof(wd_stack), 120);
        }
        wii_game_start();
        log_printf("game: mainproc started, host loop running\n");
        if (sd_ok) log_flush(app_path("halfluck.log"));
    }

    /* status colour: green = ROM verified, amber = wrong ROM, red = no ROM */
    bg = rs == ROM_OK ? (GXColor){0, 64, 0, 255}
       : rs == ROM_BADHASH ? (GXColor){96, 64, 0, 255} : (GXColor){96, 0, 0, 255};

    t0 = gettime();
    for (;;) {
        u32 down;
        s8 sx;
        if (game_running) {
            /* the game thread scans the pads (ultra/os_cont.c); HOME exits */
            down = 0;
            sx = 0;
            if (host_home_pressed || power_pressed || reset_pressed) break;
        } else {
            host_input_lock();
            PAD_ScanPads();
            WPAD_ScanPads();
            down = WPAD_ButtonsDown(0);
            sx = PAD_StickX(0);
            host_input_unlock();
            if ((down & WPAD_BUTTON_HOME) || (PAD_ButtonsDown(0) & PAD_BUTTON_START) || power_pressed ||
                reset_pressed)
                break;
        }

        if (game_running) {
            /* the game owns GX now (scheduler thread); host only paces and logs */
            VIDEO_WaitVSync();
            frame++;
            host_frames = frame;
            /* one shot every 5 s, plus bursts of 4 consecutive frames to spot flicker */
            if (autotest && !tour && !portrait_test && !intro_test && !bot_video && (frame % 300) == 75 && !capture_req) capture_req = 1;
            if (autotest && !tour && !portrait_test && !intro_test && !bot_video && (frame % 900) == 600) capture_req = 4; /* 4 consecutive game frames */
            if ((tour || head_cam) && (tour_done || frame >= 60 * 60 * 30)) break;
            if (intro_test && (intro_test_done || frame >= (intro_demo_video ? 12000 : intro_cast_test ? 6800 : 2400))) break;
            if (portrait_test && ((portrait_open && frame - portrait_open >= 250) || frame >= 1800)) break;
            if (wii_test_multiplayer && frame >= 590) break;
            if (autotest && !tour && frame >= 60 * 120) break;
            continue;
        }
        angle += 1.0f + sx / 32.0f;
        gx_draw_scene(angle, bg);
        GX_DrawDone();

        if ((frame % 60) == 0 && frame) {
            log_printf("t=%ds gfx tasks %u audio tasks %u\n", frame / 60, (unsigned)gfx_tasks,
                       (unsigned)audio_tasks);
        }
        if (autotest && frame == 120) {
            int r = efb_capture_bmp(app_path("shot.bmp"));
            u64 t1 = gettime();
            log_printf("autotest: 120 frames in %u ms, capture %s\n",
                       (unsigned)ticks_to_millisecs(t1 - t0), r == 0 ? "ok" : "failed");
        }

        cur_fb ^= 1;
        GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
        GX_SetColorUpdate(GX_TRUE);
        GX_CopyDisp(xfb[cur_fb], GX_TRUE);
        GX_Flush();
        VIDEO_SetNextFramebuffer(xfb[cur_fb]);
        VIDEO_Flush();
        VIDEO_WaitVSync();
        frame++;
        host_frames = frame;
        if (autotest && frame >= 60 * 20) break;
    }

    wii_music_shutdown();
    log_printf("exit after %d frames\n", frame);
    if (sd_ok) {
        log_flush(app_path("halfluck.log"));
        log_freeze();
        fatUnmount("sd:");
    }
    AUDIO_StopDMA();
    if (autotest || power_pressed) SYS_ResetSystem(SYS_POWEROFF, 0, 0);
    if (reset_pressed) SYS_ResetSystem(SYS_RETURNTOMENU, 0, 0);
    /* back to whatever started us: exit() jumps to the loader's return stub
     * (HBC, RVLoader, ...) and only falls back to the Wii menu without one */
    exit(0);
    return 0;
}

