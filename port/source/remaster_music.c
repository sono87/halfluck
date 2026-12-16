#include "remaster_music.h"

#include <gccore.h>
#include <ogc/irq.h>
#include <ogc/lwp.h>
#include <ogc/mutex.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define CHANNELS 3
#define BUFFER_FRAMES 16384
#define BUFFER_MASK (BUFFER_FRAMES - 1)
#define READ_FRAMES 4096

typedef struct {
    s16 left, right;
} StereoFrame;

typedef struct {
    FILE *file;
    u32 track, position, loop_start, end, loops;
    StereoFrame samples[BUFFER_FRAMES];
    volatile u32 read, write, volume, active, finished;
    u32 half, frames_played, frames_missing;
} MusicStream;

static MusicStream streams[CHANNELS];
static lwp_t worker;
static mutex_t streams_lock;
static u8 worker_stack[16 * 1024] ATTRIBUTE_ALIGN(32);
static volatile int ready, stop_worker;
extern char wii_app_dir[];
extern void log_printf(const char *fmt, ...);

/* The worker and play/stop hold the same mutex. Only the AI callback consumes
 * published frames. Disk reads and seeks never run in interrupt context. */
static void fill_stream(MusicStream *stream)
{
    u32 write = stream->write;
    u32 free_frames = (stream->read - write - 1) & BUFFER_MASK;
    if (!stream->file || stream->finished || free_frames < READ_FRAMES)
        return;
    if (stream->position == stream->end) {
        if (!stream->loops ||
            fseek(stream->file, 16 + stream->loop_start * sizeof(StereoFrame), SEEK_SET)) {
            stream->finished = 1;
            return;
        }
        stream->position = stream->loop_start;
    }

    u32 count = stream->end - stream->position;
    if (count > READ_FRAMES)
        count = READ_FRAMES;
    if (count > BUFFER_FRAMES - write)
        count = BUFFER_FRAMES - write;
    u32 got = fread(stream->samples + write, sizeof(StereoFrame), count, stream->file);
    stream->position += got;
    u32 irq = IRQ_Disable();
    stream->write = (write + got) & BUFFER_MASK;
    if (got != count)
        stream->finished = 1;
    IRQ_Restore(irq);
}

static void *read_music(void *unused)
{
    while (!stop_worker) {
        LWP_MutexLock(streams_lock);
        for (u32 i = 0; i < CHANNELS; i++)
            fill_stream(&streams[i]);
        LWP_MutexUnlock(streams_lock);
        usleep(12000);
    }
    return NULL;
}

void wii_music_init(void)
{
    if (LWP_MutexInit(&streams_lock, false))
        return;
    if (LWP_CreateThread(&worker, read_music, NULL, worker_stack, sizeof(worker_stack), 52)) {
        LWP_MutexDestroy(streams_lock);
        return;
    }
    ready = 1;
}

/* Called while the stream mutex is held. Mark inactive before freeing or
 * replacing its file so the callback can finish with the old buffer. */
static void stop_stream(MusicStream *stream)
{
    u32 irq = IRQ_Disable();
    stream->active = 0;
    IRQ_Restore(irq);
    if (stream->file) {
        log_printf("HD music: track %u played %u frames, %u missing\n",
                   stream->track, stream->frames_played, stream->frames_missing);
        fclose(stream->file);
        stream->file = NULL;
    }
}

void wii_music_shutdown(void)
{
    if (!ready)
        return;
    ready = 0;
    stop_worker = 1;
    LWP_JoinThread(worker, NULL);
    LWP_MutexLock(streams_lock);
    for (u32 i = 0; i < CHANNELS; i++)
        stop_stream(&streams[i]);
    LWP_MutexUnlock(streams_lock);
}

void wii_music_play(unsigned channel, unsigned track)
{
    if (!ready || channel >= CHANNELS)
        return;
    char path[128];
    u32 header[4];
    MusicStream *stream = &streams[channel];
    snprintf(path, sizeof(path), "%s/hdmusic/%02u.pcm", wii_app_dir, track);
    LWP_MutexLock(streams_lock);
    if (!ready) {
        LWP_MutexUnlock(streams_lock);
        return;
    }
    stop_stream(stream);
    FILE *file = fopen(path, "rb");
    if (file && fread(header, sizeof(u32), 4, file) == 4 &&
        header[0] == 0x47454d31 && header[1] < header[2] &&
        header[2] <= 24000u * 60 * 15 && header[3] <= 1) {
        stream->track = track;
        stream->position = stream->read = stream->write = stream->half = 0;
        stream->volume = stream->finished = 0;
        stream->frames_played = stream->frames_missing = 0;
        stream->loop_start = header[1];
        stream->end = header[2];
        stream->loops = header[3];
        stream->file = file;
        fill_stream(stream);
        if (stream->write && !stream->finished) {
            stream->active = 1;
            log_printf("HD music: track %u channel %u, %u frames at 24000 Hz\n",
                       track, channel + 1, stream->end);
        } else {
            stop_stream(stream);
        }
    } else if (file) {
        fclose(file);
    }
    LWP_MutexUnlock(streams_lock);
}

void wii_music_stop(unsigned channel)
{
    if (ready && channel < CHANNELS) {
        LWP_MutexLock(streams_lock);
        stop_stream(&streams[channel]);
        LWP_MutexUnlock(streams_lock);
    }
}

int wii_music_volume(unsigned channel, unsigned volume)
{
    if (!ready || channel >= CHANNELS || !streams[channel].active)
        return 0;
    streams[channel].volume = volume > 0x7fff ? 0x7fff : volume;
    return 1;
}

static s32 clamp_sample(s32 value)
{
    if (value > 32767)
        return 32767;
    if (value < -32768)
        return -32768;
    return value;
}

void wii_music_mix(unsigned *samples, unsigned count)
{
    for (u32 j = 0; j < CHANNELS; j++) {
        MusicStream *stream = &streams[j];
        if (!stream->active)
            continue;
        u32 read = stream->read, write = stream->write;
        u32 half = stream->half;
        s32 volume = stream->volume;
        u32 i;
        for (i = 0; i < count && read != write; i++) {
            StereoFrame frame = stream->samples[read];
            u32 next = (read + 1) & BUFFER_MASK;
            s32 left = frame.left, right = frame.right;
            if (half) {
                if (next != write) {
                    left = (left + stream->samples[next].left) >> 1;
                    right = (right + stream->samples[next].right) >> 1;
                }
                read = next;
            }
            half ^= 1;
            left = clamp_sample((s16)samples[i] + ((left * volume) >> 15));
            right = clamp_sample((s16)(samples[i] >> 16) + ((right * volume) >> 15));
            samples[i] = (u32)(u16)right << 16 | (u16)left;
        }
        stream->read = read;
        stream->half = half;
        stream->frames_played += i;
        if (!stream->finished)
            stream->frames_missing += count - i;
    }
}
