#include <ultra64.h>
#include <PR/libaudio.h>
#include "../source/remaster_sfx.h"

#define CUES 262

static struct {
    ALSound sound;
    ALWaveTable wave;
    ALKeyMap key;
    ALEnvelope envelope;
    ALRawLoop loop;
} replacements[CUES];

void wii_sfx_install(ALBank *bank)
{
    unsigned count, i;
    const WiiSfxEntry *entries = wii_sfx_entries(&count);
    ALInstrument *instrument;
    if (!bank || !bank->instCount || !count)
        return;
    instrument = bank->instArray[0];
    if (!instrument)
        return;

    for (i = 0; i < count; i++) {
        const WiiSfxEntry *entry = &entries[i];
        unsigned id = entry->id;
        ALSound *stock;
        if (!id || id > instrument->soundCount || id >= CUES)
            continue;
        /* sndPlaySfx numbers bank entries from one; the bank table starts at zero. */
        stock = instrument->soundArray[id-1];
        if (!stock)
            continue;
        replacements[id].sound = *stock;
        replacements[id].key = *stock->keyMap;
        replacements[id].envelope = *stock->envelope;
        replacements[id].wave.base = (u8 *)(WII_SFX_ADDRESS | entry->start);
        replacements[id].wave.len = entry->samples * 2;
        replacements[id].wave.type = AL_RAW16_WAVE;
        replacements[id].wave.flags = 1;
        replacements[id].sound.wavetable = &replacements[id].wave;
        replacements[id].sound.keyMap = &replacements[id].key;
        replacements[id].sound.envelope = &replacements[id].envelope;
        /* The exported cue already contains its layers and envelope. Retain the
         * native event handles, gain, positioning and per-emitter pitch changes. */
        replacements[id].key.velocityMin = 0;
        replacements[id].key.velocityMax = 0;
        replacements[id].key.keyMin &= 0x3f;
        replacements[id].key.keyBase = 60;
        replacements[id].key.detune = 0;
        replacements[id].envelope.attackTime = 0;
        replacements[id].envelope.attackVolume = 127;
        replacements[id].envelope.decayVolume = 127;
        replacements[id].wave.waveInfo.rawWave.loop = NULL;
        if (entry->loop_end) {
            replacements[id].envelope.decayTime = -1;
            replacements[id].loop.start = entry->loop_start;
            replacements[id].loop.end = entry->loop_end;
            replacements[id].loop.count = (unsigned)-1;
            replacements[id].wave.waveInfo.rawWave.loop = &replacements[id].loop;
        } else {
            replacements[id].envelope.decayTime = ((u64)entry->samples * 1000000) / 22050;
        }
        instrument->soundArray[id-1] = &replacements[id].sound;
    }
}
