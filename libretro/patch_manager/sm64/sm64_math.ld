OUTPUT_FORMAT("elf32-tradbigmips")
SECTIONS
{
   /* Below math_util.c (0x80378800), in memory the USA and Japan
    * cartridges leave empty */
   . = 0x80378000;
   .text : { *(.text.math) }
   /DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.comment) *(.gnu.attributes) *(.mdebug*) *(.note*) *(.eh_frame*) }
}
