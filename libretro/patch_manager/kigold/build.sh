#!/bin/sh
# Rebuilds kig_fps_code.h, the words of kig_fps.c, kig_sprites.c, kig_audio.c, kig_xpak.c, kig_inflate.c and kig_fps.S the core writes into the
# game's memory. Needs a mips-linux-gnu GCC and binutils (Debian:
# gcc-mips-linux-gnu) and python3. The header is kept in the tree: the
# core's own build needs none of this.
set -e
cd "$(dirname "$0")"
CC=${MIPS_CC:-mips-linux-gnu-gcc}
LD=${MIPS_LD:-mips-linux-gnu-ld}
OBJCOPY=${MIPS_OBJCOPY:-mips-linux-gnu-objcopy}
NM=${MIPS_NM:-mips-linux-gnu-nm}
KIG_OUT=${TMPDIR:-/tmp}/kig_fps.$$
mkdir -p "$KIG_OUT"
FLAGS="-EB -mips3 -mabi=32 -mfp32 -mhard-float -fno-math-errno -fno-trapping-math -mno-abicalls -fno-pic -G0 -mno-check-zero-division -ffreestanding -nostdlib -fno-builtin -fno-asynchronous-unwind-tables -O2 -std=c89 -pedantic -Wall -Wextra -Werror"
for V in R0 R1 R2 EU; do
   $CC $FLAGS -DKV=$V -c kig_fps.c -o "$KIG_OUT/kig_fps_c.o"
   $CC $FLAGS -DKV=$V -c kig_fps.S -o "$KIG_OUT/kig_fps_s.o"
   $CC $FLAGS -DKV=$V -c kig_sprites.c -o "$KIG_OUT/kig_sprites.o"
   $CC $FLAGS -DKV=$V -c kig_audio.c -o "$KIG_OUT/kig_audio.o"
   $CC $FLAGS -DKV=$V -c kig_xpak.c -o "$KIG_OUT/kig_xpak.o"
   $CC $FLAGS -DKV=$V -c kig_inflate.c -o "$KIG_OUT/kig_inflate.o"
   $LD -EB -T kig_fps.ld "$KIG_OUT/kig_fps_s.o" "$KIG_OUT/kig_fps_c.o" "$KIG_OUT/kig_sprites.o" "$KIG_OUT/kig_audio.o" "$KIG_OUT/kig_xpak.o" "$KIG_OUT/kig_inflate.o" -o "$KIG_OUT/kig_fps.elf"
   $OBJCOPY -O binary -j .text "$KIG_OUT/kig_fps.elf" "$KIG_OUT/kig_fps_$V.bin"
   $OBJCOPY -O binary -j .text2 "$KIG_OUT/kig_fps.elf" "$KIG_OUT/kig_sprites_$V.bin"
   $OBJCOPY -O binary -j .text3 "$KIG_OUT/kig_fps.elf" "$KIG_OUT/kig_xpak_$V.bin"
   $OBJCOPY -O binary -j .text4 "$KIG_OUT/kig_fps.elf" "$KIG_OUT/kig_inflate_$V.bin"
   $NM "$KIG_OUT/kig_fps.elf" > "$KIG_OUT/kig_fps_$V.sym"
done
python3 gen.py "$KIG_OUT" > kig_fps_code.h
rm -rf "$KIG_OUT"
