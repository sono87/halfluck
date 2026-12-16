#!/usr/bin/env bash
# Prepares ./decomp: the public n64decomp/007 sources at the pinned commit,
# the Wii patch applied, built against YOUR OWN ROM.
#   scripts/setup-decomp.sh /path/to/your/cartridge-dump.z64
# Needs: git, docker. The ROM must be the NTSC-U release (SHA1 abe01e4a...).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ROM="${1:?usage: $0 <your own dump of the supported cartridge (.z64)>}"
COMMIT="$(cat "$ROOT/patches/DECOMP_COMMIT")"
WANT=abe01e4aeb033b6c0836819f549c791b26cfde83
# Accept .z64, .v64 (byteswapped) and .n64 (little endian) dumps: normalise to .z64.
Z64="$(mktemp)"
python3 - "$ROM" "$Z64" <<'PY'
import sys
d = bytearray(open(sys.argv[1], 'rb').read())
h = bytes(d[:4])
if h == b'\x37\x80\x40\x12':
    d[0::2], d[1::2] = d[1::2], d[0::2]
elif h == b'\x40\x12\x37\x80':
    for i in range(0, len(d), 4): d[i:i+4] = d[i:i+4][::-1]
open(sys.argv[2], 'wb').write(d)
PY
ROM="$Z64"
HAVE="$(sha1sum "$ROM" | cut -d' ' -f1)"
[ "$HAVE" = "$WANT" ] || { echo "ROM SHA1 $HAVE is not the supported cartridge dump ($WANT)"; exit 1; }

if [ ! -d "$ROOT/decomp/.git" ]; then
  git -c core.autocrlf=false clone https://github.com/n64decomp/007.git "$ROOT/decomp"
fi
cd "$ROOT/decomp"
git checkout -q "$COMMIT"
cp "$ROM" baserom.u.z64

docker build -t ge007-build .
docker run --rm -v "$ROOT/decomp:/home/dev/project" ge007-build make extract_u convert_props convert_chrs convert_guns
# Build the unmodified decomp first: it must reproduce your ROM byte for byte,
# and the Wii build reads its link map and generated headers.
docker run --rm -v "$ROOT/decomp:/home/dev/project" ge007-build make
# Only then apply the Wii changes (they are not meant for the N64 compiler).
if git apply --check "$ROOT/patches/n64decomp-007-wii.patch" 2>/dev/null; then
  git apply "$ROOT/patches/n64decomp-007-wii.patch"
  git apply "$ROOT/patches/n64decomp-007-cheats.patch"
fi
docker run --rm -v "$ROOT/decomp:/home/dev/project" ge007-build bash tools/wii_ido_preprocess.sh
mkdir -p "$ROOT/port/game/pre"
cp build/wii_pre/*.i "$ROOT/port/game/pre/"
echo "decomp ready: $ROOT/decomp"
