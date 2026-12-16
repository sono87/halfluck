# Notice and disclaimer

Half Luck is an unofficial, non-commercial fan project. It is not affiliated
with, endorsed by, sponsored by or approved by the owners of the original game,
its publishers, its developers, the owners of the film and character rights it
is based on, or the makers of the consoles it ran on or runs on. GoldenEye 007
is named only to say which game this port runs. All names and trademarks belong
to their respective owners.

## What this repository holds

- Original code written for this project: the Wii host code, the GX renderer,
  the libultra replacement, the installer and the HD asset pipeline.
  License: MIT (see LICENSE).
- Patches (`patches/`) and build tables (`upstream/`, `port/game/n64syms.keep`)
  that adapt the public, community-made decompilation project
  (n64decomp/007 on GitHub) to the Wii. The patches are diffs: as every diff
  does, they repeat a few surrounding lines of that project so they can be
  placed. The installer downloads the decompilation itself from its own
  public repository; it is not included here.
- Third-party code under its own open-source license, kept with that license:
  `tools/hdexport/chain/pc-hd` (MIT, see the LICENSE file there),
  `tools/hdexport/extract` (0BSD) and `tools/hdexport/vendor/pcpp` (BSD).
- An original icon and logo.
- One short gameplay clip (`docs/dam-hd-n64-switch.gif`), captured from this
  port, to show what the project does.

## What it does not hold, and must never hold

- No ROM, and no data, text, graphics, models, sound or music extracted from
  any release of the original game or its re-release.
- No encryption keys and no tools or instructions to decrypt anything.

## Your responsibility

To play, you supply a dump of a cartridge you own and, for HD mode, files from
a copy of the re-release you own. Everything is built on your own computer and
stays there. Check the rules that apply where you live.

- Do not share the files the installer makes.
- Do not open issues or pull requests that contain, request or link to game
  data, ROMs or keys. They will be closed and deleted.

## No warranty

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND. Use it at your
own risk. Modifying or running homebrew on your console is at your own risk.
