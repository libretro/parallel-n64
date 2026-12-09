#!/bin/sh
# Rebuilds sm64_xpak_code.h, the words of sm64_xpak.c, sm64_xpak.S and
# sm64_mio0.S, sm64_math.S, sm64_draw.S and sm64_update.S the core writes into the game's memory. Needs a mips-linux-gnu GCC and
# binutils (Debian: gcc-mips-linux-gnu) and python3. The header is kept in
# the tree: the core's own build needs none of this.
set -e
cd "$(dirname "$0")"
CC=${MIPS_CC:-mips-linux-gnu-gcc}
LD=${MIPS_LD:-mips-linux-gnu-ld}
OBJCOPY=${MIPS_OBJCOPY:-mips-linux-gnu-objcopy}
NM=${MIPS_NM:-mips-linux-gnu-nm}
SM64_OUT=${TMPDIR:-/tmp}/sm64_xpak.$$
mkdir -p "$SM64_OUT"
FLAGS="-EB -mips3 -mabi=32 -mfp32 -mhard-float -fno-math-errno -fno-trapping-math -mno-abicalls -fno-pic -G0 -mno-check-zero-division -ffreestanding -nostdlib -fno-builtin -fno-asynchronous-unwind-tables -O2 -std=c89 -pedantic -Wall -Wextra -Werror"
for V in US JP EU SH LN; do
   $CC $FLAGS -DSV=$V -c sm64_xpak.c -o "$SM64_OUT/sm64_xpak.o"
   $CC $FLAGS -DSV=$V -c sm64_xpak.S -o "$SM64_OUT/sm64_xpak_s.o"
   $LD -EB -T sm64_xpak.ld "$SM64_OUT/sm64_xpak_s.o" "$SM64_OUT/sm64_xpak.o" -o "$SM64_OUT/sm64_xpak.elf"
   $OBJCOPY -O binary -j .text "$SM64_OUT/sm64_xpak.elf" "$SM64_OUT/sm64_xpak_$V.bin"
   $NM "$SM64_OUT/sm64_xpak.elf" > "$SM64_OUT/sm64_xpak_$V.sym"
done
$CC $FLAGS -c sm64_mio0.S -o "$SM64_OUT/sm64_mio0.o"
$LD -EB -T sm64_mio0.ld "$SM64_OUT/sm64_mio0.o" -o "$SM64_OUT/sm64_mio0.elf"
$OBJCOPY -O binary -j .text "$SM64_OUT/sm64_mio0.elf" "$SM64_OUT/sm64_mio0.bin"
$NM "$SM64_OUT/sm64_mio0.elf" > "$SM64_OUT/sm64_mio0.sym"
for F in sm64_draw sm64_update; do
   for V in US JP; do
      $CC $FLAGS -DSV=$V -c $F.S -o "$SM64_OUT/$F.o"
      $LD -EB -T $F.ld "$SM64_OUT/$F.o" -o "$SM64_OUT/$F.elf"
      $OBJCOPY -O binary -j .text "$SM64_OUT/$F.elf" "$SM64_OUT/${F}_$V.bin"
      $NM "$SM64_OUT/$F.elf" > "$SM64_OUT/${F}_$V.sym"
   done
done
$CC $FLAGS -c sm64_math.S -o "$SM64_OUT/sm64_math.o"
$LD -EB -T sm64_math.ld "$SM64_OUT/sm64_math.o" -o "$SM64_OUT/sm64_math.elf"
$OBJCOPY -O binary -j .text "$SM64_OUT/sm64_math.elf" "$SM64_OUT/sm64_math.bin"
$NM "$SM64_OUT/sm64_math.elf" > "$SM64_OUT/sm64_math.sym"
python3 gen.py "$SM64_OUT" > sm64_xpak_code.h
rm -rf "$SM64_OUT"
