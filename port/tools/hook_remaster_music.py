from pathlib import Path
import sys

source, target = map(Path, sys.argv[1:])
code = source.read_text()


def replace(before, after):
    global code
    assert code.count(before) == 1, before
    code = code.replace(before, after)


for player in range(1, 4):
    channel = player - 1
    play = f"    musicTrack{player}ApplySeqpVol(musicTrack{player}GetVolume());"
    replace(play, f"    wii_music_play({channel}, track);\n{play}")
    stop = f"    g_musicXTrack{player}Fade = MUSIC_FADESTATE_UNSET;\n\n    if (g_musicXTrack{player}CurrentTrackNum"
    replace(stop, f"    wii_music_stop({channel});\n{stop}")
    vol = f"    alCSPSetVol(g_musicXTrack{player}SeqPlayer, t1);"
    replace(vol, f"    if (wii_music_volume({channel}, t1)) t1 = 0;\n{vol}")

replace("        g_musicSfxBufferPtr = sfxBank->bankArray[0];",
        "        g_musicSfxBufferPtr = sfxBank->bankArray[0];\n"
        "        { extern void wii_sfx_install(ALBank *); wii_sfx_install(g_musicSfxBufferPtr); }")

target.write_text(
    "extern void wii_music_play(unsigned, unsigned);\n"
    "extern void wii_music_stop(unsigned);\n"
    "extern int wii_music_volume(unsigned, unsigned);\n" + code
)

