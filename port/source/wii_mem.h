#ifndef GE_WII_MEM_H
#define GE_WII_MEM_H
#include <gctypes.h>

void *mem2_reserve(u32 size); /* 32-byte aligned, permanent */
u32 mem1_free(void);
u32 mem2_free(void);

#endif
