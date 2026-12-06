OUTPUT_FORMAT("elf32-tradbigmips")
SECTIONS
{
   /* The main thread's stack is 0x80007E30 to 0x8000BE30. What the code
    * keeps is first, the setting the core writes at its start. */
   . = 0x80007E40;
   .state (NOLOAD) : { kig = .; . += 0x15A0; }
   . = 0x800093E0;
   .text : { *(.text.entry) *(.text*) *(.rodata*) *(.data*) }
   /DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.comment) *(.gnu.attributes) *(.mdebug*) *(.note*) *(.eh_frame*) }
   .bss : { *(.bss*) *(COMMON) }
}
