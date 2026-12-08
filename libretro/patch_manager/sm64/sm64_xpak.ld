OUTPUT_FORMAT("elf32-tradbigmips")
SECTIONS
{
   /* In the 4 MiB the Expansion Pak adds, which the game never uses (its
    * first words the boot's test of the memory's size): the code in 4 KiB
    * of its own, then the list of what is kept; the data from 0x80410000 */
   . = 0x80401100;
   .text : { *(.text.entry) *sm64_xpak.o(.text* .rodata* .data*) sm64_xpak_end = .; }
   . = 0x80402000;
   .xpak (NOLOAD) : { sm64_xpak = .; . += 0x814; }
   /DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.comment) *(.gnu.attributes) *(.mdebug*) *(.note*) *(.eh_frame*) }
   .bss : { *(.bss*) *(COMMON) }
}
