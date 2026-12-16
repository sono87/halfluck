#ifndef WII_DAM_WORLD_H
#define WII_DAM_WORLD_H
#include <gctypes.h>

extern volatile int wii_dam_world_ready;
void dam_world_open(const char *path);
void campaign_world_init(unsigned capacity);
void campaign_world_preload(int stage);
void campaign_world_sync(void);
void campaign_world_end_task(void);
int wii_hd_world_available(int stage);
int wii_dam_prop_exists(unsigned id);
int dam_prop_draw(unsigned model,const f32 clip[4][4],f32 za,f32 zb,
                  const f32 viewport[4],const u32 scissor[4],u32 w,u32 h,unsigned phases);
int dam_world_draw(const f32 origin[3], const f32 folded[4][4], f32 za, f32 zb,
                   const f32 viewport[4], u32 width, u32 height);
int wii_intro_draw(unsigned scene, unsigned tick, u32 width, u32 height, int widescreen);
unsigned dam_camera_count(void);
void dam_camera_draw(unsigned pose, f32 blend, u32 width, u32 height, int widescreen);
int wii_dam_actor_exists(unsigned id, unsigned matrices);
int dam_actor_loaded(unsigned id, unsigned matrices);
void dam_actor_draw(unsigned id,const f32 clips[][4][4],f32 za,f32 zb,
                    const f32 viewport[4],const u32 scissor[4],const u32 switches[2],u8 opacity,int separate_head);
#endif
