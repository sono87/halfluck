# Half Luck (Wii) v1

**Play it the way it was meant to be played back in the day.**

![Switching between HD and N64 graphics on Dam, running on the Wii port](docs/dam-hd-n64-switch.gif)

*Switching from HD to N64 graphics while playing (captured from the Wii port).*

Half Luck is a native Wii port of the 1997 N64 first-person shooter
**GoldenEye 007**. It renders
directly through GX (no emulation) and lets you switch between the original
N64 look and optional HD assets while you play.

> **Unofficial fan project.** Not affiliated with or endorsed by any rights
> holder. This repository contains **no game data**: no ROM, no assets, no
> keys. You build the game yourself from your own legally obtained copies.
> See [NOTICE.md](NOTICE.md) before you use or share anything.

## Features

- **HD and N64 graphics switch**, at any time while playing
- **60 FPS**
- **All cheats** unlocked (optional)
- **All levels** open, every difficulty (optional)
- **Working multiplayer**

## Status

This is the first public release (v1). It works, but it **needs testing and
improving**. Expect bugs, especially on real Wii hardware (some depth and
flicker issues only show on the console, not in Dolphin).

**Feel free to contribute.** Anyone may copy, change and share this code to
make it better. See [CONTRIBUTING.md](CONTRIBUTING.md) and [LICENSE](LICENSE).

## Install

Double-click `Install.vbs` (Windows, no console window) or `Install.bat`.
On macOS or Linux, run `python tools/hdexport/wizard.py`
(macOS, Linux). Fill in four fields and press **Install**:

| Field | What to pick |
|---|---|
| N64 ROM (.z64) | Your own dump of the supported cartridge (USA), SHA-1 `abe01e4aeb033b6c0836819f549c791b26cfde83` |
| Remaster download (.zip) | Your own copy of the supported console package (the .zip as you have it, or the package file in it) |
| Unencrypted default.xex | An unencrypted copy of that package's `default.xex` (see below) |
| Install to | The root of the Wii's FAT32 SD card or USB stick |

Every input is checked first (the ROM and the package by their checksums);
anything else is refused. Missing folders are created. A progress bar shows
the elapsed and remaining time; the first install takes about half an hour,
later ones a few minutes. The game lands in `apps/halfluck` on the card.

The `default.xex` in the download is encrypted, and the installer does not
decrypt it. How to obtain an unencrypted copy from your own copy is up to you
and is not covered here.

The installer builds the game on your computer. It needs three free programs,
which it does not include. Its "Build tools" page checks for them: Git and
FFmpeg install with one click (Windows' own winget), devkitPro links to its
official download page:

- [Git](https://git-scm.com/downloads)
- [devkitPro](https://devkitpro.org/wiki/Getting_Started) with devkitPPC and libogc
- [FFmpeg](https://ffmpeg.org/download.html)

Python comes with the release download (the `python` folder in the release zip on the Releases page; it is not in git, see
`tools/make_python_bundle.py`). No Docker is needed.
The only download is the open-source decomp source code, fetched with git.

## Playing

Start **Half Luck** from the Homebrew Channel.

| Controller | Switch between HD and N64 graphics |
|---|---|
| GameCube controller | **Z** |
| Classic Controller | L + R + D-pad up |
| Wii Remote | + and - and D-pad up together |

HOME on a Wii Remote returns to the loader.

Options: the installer's Options page sets all of these. You can also put an
empty file with one of these names in `apps/halfluck`, and delete it to turn
the option off again.

| File | Effect |
|---|---|
| `cheats` | Every cheat of the cheat menu is unlocked from the start |
| `alllevels` | Every mission, difficulty and the custom mode is open from the start |
| `fps` | Shows the FPS counter |
| `n64layout` | N64 pad on the GameCube port (e.g. through an adapter): Z fires, R aims |

## Command line

```sh
python tools/hdexport/export.py --rom <your ROM .z64> --source <your download .zip> \
    --xex <unencrypted default.xex> --dest <SD card root>
```

## Layout

| Path | Contents |
|---|---|
| `port/` | Wii host code (`source/`), libultra replacement (`ultra/`), GX renderer (`gfx/`), build-time converters (`tools/`) |
| `tools/hdexport/` | The installer and the HD asset pipeline |
| `meta/` | Homebrew Channel `meta.xml` and an original icon |

## Contributing

Bug reports, test results (especially from real Wii hardware) and pull
requests are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md).

## License and legal

- Original code: MIT, see [LICENSE](LICENSE). Copy it, change it, share it.
- Third-party code keeps its own license (see [NOTICE.md](NOTICE.md)).
- No game data is included or may be added. See [NOTICE.md](NOTICE.md).

