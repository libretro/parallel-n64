OUTPUT_FORMAT("elf32-tradbigmips")
SECTIONS
{
   /* The main thread's stack is 0x80007E30 to 0x8000BE30, used from its
    * top down to 0x8000B060 at the lowest seen. What the code keeps that
    * the core clears is first, the setting the core writes at its start;
    * then FPS Unlock's code, in 4 KiB of its own: the recompiler makes code
    * again when the 4 KiB it lies in are written to. Then the rest of what
    * FPS Unlock keeps, and after it the code of the sprites' part, which
    * is of Code Optimizations too and goes in without the other. */
   . = 0x80007E40;
   .state (NOLOAD) : { kig = .; . += 0x140; kig_sprites = .; . += 0x40; }
   . = 0x80008000;
   .text : { *(.text.entry) *kig_fps_c.o(.text* .rodata* .data*) }
   . = 0x80009000;
   .big (NOLOAD) : { kig_big = .; . += 0x1300; }
   . = 0x8000A400;
   .text2 : { *(.text.sprites) *kig_sprites.o(.text* .rodata* .data*) *(.text.audio) *kig_audio.o(.text* .rodata* .data*) kig_end = .; }
   /* The inflater's codes read faster (kig_inflate.c), of Code
    * Optimizations and of Expansion Pak Enhancements */
   . = 0x8000A780;
   .text4 : { kig_inflate_start = .; *kig_inflate.o(.text* .rodata* .data*) kig_inflate_end = .; }
   /* Expansion Pak Enhancements: in the 4 MiB the Expansion Pak adds and
    * the game never uses (its first words the boot's test of the memory's
    * size), the code in 4 KiB of its own, then what it keeps */
   . = 0x80401100;
   .text3 : { *(.text.xpak) *kig_xpak.o(.text* .rodata* .data*) kig_xpak_end = .; }
   . = 0x80402000;
   .xpak (NOLOAD) : { kig_xpak = .; . += 0x4510; }
   /DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.comment) *(.gnu.attributes) *(.mdebug*) *(.note*) *(.eh_frame*) }
   .bss : { *(.bss*) *(COMMON) }
}
