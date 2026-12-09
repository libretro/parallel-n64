OUTPUT_FORMAT("elf32-tradbigmips")
SECTIONS
{
   /* Below sm64_draw.S (0x80377000), in memory the USA and Japan
    * cartridges leave empty */
   . = 0x80376C00;
   .text : { *(.text.update) }
   /DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.comment) *(.gnu.attributes) *(.mdebug*) *(.note*) *(.eh_frame*) }
}
