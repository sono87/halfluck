/*
 * Wii entry into the game: the equivalent of init() after the N64-only steps.
 * Called from the host main thread once video, storage and the ROM are up.
 */
#include <ultra64.h>
#include "thread_config.h"

extern OSThread mainThread;
extern u8 sp_main[];
extern void mainproc(void *args);
extern void *setSPToEnd(u8 *stack, u32 size);

void wii_game_start(void)
{
    osInitialize();
    osCreateThread(&mainThread, MAIN_THREAD_ID, &mainproc, NULL, NULL, MAIN_THREAD_PRIORITY);
    osStartThread(&mainThread);
}
