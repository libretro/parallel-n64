OUTPUT_FORMAT("elf32-tradbigmips")
SECTIONS
{
   /* Below sm64_math.S (0x80378000), in memory the USA and Japan
    * cartridges leave empty */
   . = 0x80377000;
   .text : { *(.text.draw) }
   /DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.comment) *(.gnu.attributes) *(.mdebug*) *(.note*) *(.eh_frame*) }
}
