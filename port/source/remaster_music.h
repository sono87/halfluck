#ifndef WII_REMASTER_STREAM_H
#define WII_REMASTER_STREAM_H

void wii_music_init(void);
void wii_music_shutdown(void);
void wii_music_play(unsigned channel, unsigned track);
void wii_music_stop(unsigned channel);
int wii_music_volume(unsigned channel, unsigned volume);
void wii_music_mix(unsigned *samples, unsigned count);

#endif
