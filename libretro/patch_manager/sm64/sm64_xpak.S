/* Ways into sm64_xpak.c, at fixed places (sm64_xpak.ld) */
    .set noreorder
    .section .text.entry, "ax"
    .globl sm64_xpak_dma
    .globl sm64_xpak_decompress
sm64_xpak_dma:
    j       sm64_xpak_dma_c
    nop
sm64_xpak_decompress:
    j       sm64_xpak_decompress_c
    nop
