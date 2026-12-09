/* Super Mario 64's five cartridges: where each has what Expansion Pak
 * Enhancements goes by. sm64_xpak.c and sm64_xpak.S are built once for
 * each (SV names the one); patch_manager.c has the words that lead into
 * them. docs/sm64-patches.md says what each place is. */
#ifndef SM64_VERSIONS_H__
#define SM64_VERSIONS_H__

/* dma_read (memory.c), decompress (decompress.s), and the calls of each in
 * load_segment_decompress and load_segment_decompress_heap. In decompress
 * (two shapes: USA and Japan, the others reordered) its sub $t1, $a1, $t2
 * and its jr $ra, which Code Optimizations checks. */
#define SM64_US_DMA          0x80278504
#define SM64_US_DECOMPRESS   0x8027F4E0
#define SM64_US_DMA_AT1      0x8027883C
#define SM64_US_DMA_AT2      0x80278918
#define SM64_US_DECOMPRESS_AT1 0x80278868
#define SM64_US_DECOMPRESS_AT2 0x80278928
#define SM64_US_DECOMPRESS_SUB 0x8027F548
#define SM64_US_DECOMPRESS_RET 0x8027F57C

#define SM64_JP_DMA          0x80277F54
#define SM64_JP_DECOMPRESS   0x8027EF30
#define SM64_JP_DMA_AT1      0x8027828C
#define SM64_JP_DMA_AT2      0x80278368
#define SM64_JP_DECOMPRESS_AT1 0x802782B8
#define SM64_JP_DECOMPRESS_AT2 0x80278378
#define SM64_JP_DECOMPRESS_SUB 0x8027EF98
#define SM64_JP_DECOMPRESS_RET 0x8027EFCC

#define SM64_EU_DMA          0x80269758
#define SM64_EU_DECOMPRESS   0x8026ED60
#define SM64_EU_DMA_AT1      0x802699E4
#define SM64_EU_DMA_AT2      0x80269A78
#define SM64_EU_DECOMPRESS_AT1 0x80269A08
#define SM64_EU_DECOMPRESS_AT2 0x80269A88
#define SM64_EU_DECOMPRESS_SUB 0x8026EDC4
#define SM64_EU_DECOMPRESS_RET 0x8026EDF0

#define SM64_SH_DMA          0x80271CB8
#define SM64_SH_DECOMPRESS   0x802772A0
#define SM64_SH_DMA_AT1      0x80271F44
#define SM64_SH_DMA_AT2      0x80271FD8
#define SM64_SH_DECOMPRESS_AT1 0x80271F68
#define SM64_SH_DECOMPRESS_AT2 0x80271FE8
#define SM64_SH_DECOMPRESS_SUB 0x80277304
#define SM64_SH_DECOMPRESS_RET 0x80277330

#define SM64_LN_DMA          0x8026D568
#define SM64_LN_DECOMPRESS   0x80272B10
#define SM64_LN_DMA_AT1      0x8026D7F4
#define SM64_LN_DMA_AT2      0x8026D888
#define SM64_LN_DECOMPRESS_AT1 0x8026D818
#define SM64_LN_DECOMPRESS_AT2 0x8026D898
#define SM64_LN_DECOMPRESS_SUB 0x80272B74
#define SM64_LN_DECOMPRESS_RET 0x80272BA0

#endif
