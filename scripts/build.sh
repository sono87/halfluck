#!/usr/bin/env bash
# Builds port/ge007.dol and assembles sd/apps/ge007/ (boot.dol, meta.xml, icon.png, your ROM).
#   scripts/build.sh /path/to/your/cartridge-dump.z64
# Needs devkitPro (devkitPPC + libogc, DEVKITPPC set) and Python 3 with Pillow.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ROM="${1:?usage: $0 <your own dump of the supported cartridge (.z64)>}"
make -C "$ROOT/port" DECOMP="$ROOT/decomp" PYTHON="${PYTHON:-python3}"
OUT="$ROOT/sd/apps/ge007"
mkdir -p "$OUT"
cp "$ROOT/port/ge007.dol" "$OUT/boot.dol"
cp "$ROOT/meta/meta.xml" "$ROOT/meta/icon.png" "$OUT/"
cp "$ROM" "$OUT/ge007.u.z64"
echo "Copy $ROOT/sd/apps to the root of your SD card or USB drive."
