/*
 * N64 Fast3D (F3D + the game's G_TRI4) display-list renderer on GX.
 *
 * Host-side unit: libogc headers only, no libultra types. The game hands
 * over display lists through the gfx task hook; everything is drawn into the
 * EFB and copied to the XFB that belongs to the game's colour image.
 */
#ifndef N64GFX_H
#define N64GFX_H

#include <gctypes.h>
#include <ogc/gx_struct.h>

/* Three host-owned external framebuffers. */
void n64gfx_init(GXRModeObj *rmode, void *const xfb[3]);

/* run one gfx task: dl is the task's data_ptr (K0 or physical) */
void n64gfx_run_task(u32 dl);

/* osViSwapBuffer: show the XFB rendered for this N64 colour image */
void n64gfx_swap(u32 cfb);

/* called after each frame has been copied to the XFB (EFB still intact) */
extern void (*n64gfx_frame_hook)(void);

/* statistics for the log */
typedef struct {
    u32 tasks, tris, rects, batches, tex_decodes, tex_hits, unknown_ops;
    u32 last_unknown;
    int fps_x10, rms_x10;
    unsigned long long bind_ticks, decode_ticks, vtx_ticks, flush_ticks, state_ticks, tri_ticks, load_ticks, rect_ticks, hook_ticks; /* CPU time in bind_tile / texture decode */
} N64GfxStats;
extern N64GfxStats n64gfx_stats;

#endif
