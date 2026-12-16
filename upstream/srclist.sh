#!/bin/sh
# Emit the decomp C sources that make up the native Wii build.
# Excluded: N64 boot/TLB/RCP plumbing and libultra os/io (replaced by port/ultra),
# assembly (replaced by port/game/asm_replacements.c), gu sinf/cosf (newlib).
D=${1:-../decomp}   # run in the decomp; output goes to upstream/game_sources.txt
sed 's|\.o$||' objs_us.txt | while read -r o; do
  case "$o" in
    src/libultra/os/*|src/libultra/io/*|src/libultrare/os/*|src/libultrare/io/*) continue;;
    src/boot|src/osMapTLB|src/tlb_random|src/tlb_resolve|src/tlb_hardwire|src/getra|src/random|src/rmon) continue;;
    src/game/chrObjRandom|src/game/math_sincos|src/game/sub_GAME_7F01D1C0) continue;;
    src/libultra/gu/sinf|src/libultra/gu/cosf|src/libultra/gu/sqrtf|src/libultra/gu/libm_vals) continue;;
    src/libultra/libc/bcopy|src/libultra/libc/bzero|src/libultra/libc/bcmp|src/libultra/libc/ll|src/libultra/libc/llcvt) continue;;
  esac
  [ -f "$D/$o.c" ] && echo "$o.c" || echo "MISSING $o" >&2
done
echo src/stacks.c
echo src/cfb.c
echo src/c_data_filler.c
