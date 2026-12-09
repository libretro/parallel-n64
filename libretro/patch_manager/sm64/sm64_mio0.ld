OUTPUT_FORMAT("elf32-tradbigmips")
SECTIONS
{
   /* After the exception vectors (the general one's last word 0x8000018C),
    * where the boot leaves words of its own that nothing runs after it;
    * libultra's variables begin at 0x80000300 */
   . = 0x80000190;
   .text : { *(.text.mio0) }
   /DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.comment) *(.gnu.attributes) *(.mdebug*) *(.note*) *(.eh_frame*) }
}
