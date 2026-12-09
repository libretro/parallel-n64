OUTPUT_FORMAT("elf32-tradbigmips")
SECTIONS
{
   /* Below sm64_draw.S (0x80376C00), in memory the USA and Japan
    * cartridges leave empty */
   . = 0x80376800;
   .text : { *(.text.update) }
   /DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.comment) *(.gnu.attributes) *(.mdebug*) *(.note*) *(.eh_frame*) }
}
