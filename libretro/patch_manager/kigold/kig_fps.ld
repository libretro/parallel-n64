OUTPUT_FORMAT("elf32-tradbigmips")
SECTIONS
{
   /* The main thread's stack is 0x80007E30 to 0x8000BE30, used from its
    * top down to 0x8000B060 at the lowest seen. What the code keeps that
    * the core clears is first, the setting the core writes at its start;
    * then the code, in 4 KiB of its own; then the rest of what it keeps. */
   . = 0x80007E40;
   .state (NOLOAD) : { kig = .; . += 0x140; kig_sprites = .; . += 0x40; }
   . = 0x80008000;
   .text : { *(.text.entry) *(.text*) *(.rodata*) *(.data*) }
   /DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.comment) *(.gnu.attributes) *(.mdebug*) *(.note*) *(.eh_frame*) }
   . = 0x80009000;
   .big (NOLOAD) : { kig_big = .; . += 0x14C0; kig_end = .; }
   .bss : { *(.bss*) *(COMMON) }
}
