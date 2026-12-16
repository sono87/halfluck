/*
 * PI: cartridge DMA becomes a copy out of the ROM image in MEM2.
 * Completion is immediate; the I/O message goes straight to its return queue.
 */
#include "shim.h"

static const u8 *rom_base;
static u32 rom_len;
static OSMesgQueue *pi_cmd_q;


void shim_set_rom(const u8 *rom, u32 size)
{
    rom_base = rom;
    rom_len = size;
}

int shim_trace_pi = 0;
static int pi_copy(s32 dir, u32 devAddr, void *dram, u32 size)
{
    u32 off = devAddr & 0x0FFFFFFF; /* accept both cart offsets and 0x10xxxxxx bus addresses */
    if (dir != OS_READ) return 0;   /* writes to cartridge space are ignored */
    if (!rom_base || off + size > rom_len) {
        shim_log("pi: bad DMA rom+%08x size %u -> %p\n", (unsigned)off, (unsigned)size, dram);
        return -1;
    }
    {
        u32 d = (u32)dram;
        if (d < 0x80004000u || d + size > N64_WINDOW_END || d + size < d) {
            shim_log("pi: bad DMA target %p size %u from rom+%08x\n", dram, (unsigned)size, (unsigned)off);
            return -1;
        }
    }
    if (shim_trace_pi) shim_log("pi: rom+%08x -> %p size %u\n", (unsigned)off, dram, (unsigned)size);
    memcpy(dram, rom_base + off, size);
    return 0;
}

void osCreatePiManager(OSPri pri, OSMesgQueue *cmdQ, OSMesg *cmdBuf, s32 cmdMsgCnt)
{
    osCreateMesgQueue(cmdQ, cmdBuf, cmdMsgCnt);
    pi_cmd_q = cmdQ;
}

s32 osPiStartDma(OSIoMesg *mb, s32 pri, s32 dir, u32 devAddr, void *vAddr, u32 nbytes, OSMesgQueue *mq)
{
    s32 r = pi_copy(dir, devAddr, vAddr, nbytes);
    if (mb) {
        mb->hdr.pri = pri;
        mb->hdr.retQueue = mq;
        mb->dramAddr = vAddr;
        mb->devAddr = devAddr;
        mb->size = nbytes;
    }
    if (mq) osSendMesg(mq, (OSMesg)mb, OS_MESG_NOBLOCK);
    return r;
}

s32 osEPiStartDma(OSPiHandle *h, OSIoMesg *mb, s32 dir)
{
    s32 r = pi_copy(dir, mb->devAddr, mb->dramAddr, mb->size);
    if (mb->hdr.retQueue) osSendMesg(mb->hdr.retQueue, (OSMesg)mb, OS_MESG_NOBLOCK);
    return r;
}

s32 osPiRawStartDma(s32 dir, u32 devAddr, void *dram, u32 size) { return pi_copy(dir, devAddr, dram, size); }
s32 __osPiRawStartDma(s32 dir, u32 devAddr, void *dram, u32 size) { return pi_copy(dir, devAddr, dram, size); }

static s32 pi_read_word(u32 devAddr, u32 *data)
{
    u32 off = devAddr & 0x0FFFFFFC;
    if (!rom_base || off + 4 > rom_len) {
        *data = 0;
        return -1;
    }
    *data = *(const u32 *)(rom_base + off); /* big-endian host: N64 byte order is native */
    return 0;
}

s32 osPiReadIo(u32 devAddr, u32 *data) { return pi_read_word(devAddr, data); }
s32 osPiRawReadIo(u32 devAddr, u32 *data) { return pi_read_word(devAddr, data); }
s32 __osPiRawReadIo(u32 devAddr, u32 *data) { return pi_read_word(devAddr, data); }
s32 osPiWriteIo(u32 devAddr, u32 data) { return 0; }
s32 osPiRawWriteIo(u32 devAddr, u32 data) { return 0; }
s32 __osPiRawWriteIo(u32 devAddr, u32 data) { return 0; }
u32 osPiGetStatus(void) { return 0; }
