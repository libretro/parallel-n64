/* One row of an SP DMA, for the CPU's DMAs and for those a microcode starts.
 *
 * Addresses and lengths are multiples of eight and both memories hold
 * host-order words, so whole words are copied as they are. A row wraps in its
 * 4 KiB of DMEM or IMEM. Past the installed RDRAM reads give zeros and writes
 * go nowhere: libdragon's IPL3 clears memory with zeros read from there. */
#ifndef M64P_DEVICE_RCP_RSP_SP_DMA_ROW_H
#define M64P_DEVICE_RCP_RSP_SP_DMA_ROW_H

#include <stdint.h>
#include <string.h>

#include <retro_inline.h>

/* How much of a row is inside RDRAM */
static INLINE uint32_t sp_dma_row_inside(uint32_t dram_size, uint32_t dramaddr, uint32_t length)
{
    if (dramaddr >= dram_size)
        return 0;
    return (length < dram_size - dramaddr) ? length : dram_size - dramaddr;
}

/* Most rows are short, and a call to memcpy costs more than copying one:
 * those of a fixed size are moves. */
static INLINE void sp_dma_row_copy(uint8_t* dst, const uint8_t* src, uint32_t size)
{
    if (size > 512) {
        memcpy(dst, src, size);
        return;
    }
    while (size >= 32) {
        memcpy(dst, src, 32);
        dst += 32;
        src += 32;
        size -= 32;
    }
    while (size != 0) {
        memcpy(dst, src, 8);
        dst += 8;
        src += 8;
        size -= 8;
    }
}

/* RDRAM to the 4 KiB at spmem */
static INLINE void sp_dma_row_read(uint8_t* spmem, uint32_t memaddr,
        const uint8_t* dram, uint32_t dram_size, uint32_t dramaddr, uint32_t length)
{
    uint32_t inside = sp_dma_row_inside(dram_size, dramaddr, length);

    memaddr &= 0xff8;
    if (inside == length && length <= 0x1000 - memaddr) {
        sp_dma_row_copy(spmem + memaddr, dram + dramaddr, length);
        return;
    }
    while (length != 0) {
        uint32_t size = 0x1000 - memaddr;

        if (inside != 0) {
            if (size > inside)
                size = inside;
            memcpy(spmem + memaddr, dram + dramaddr, size);
            inside -= size;
        }
        else {
            if (size > length)
                size = length;
            memset(spmem + memaddr, 0, size);
        }
        memaddr = (memaddr + size) & 0xff8;
        dramaddr += size;
        length -= size;
    }
}

/* The 4 KiB at spmem to RDRAM */
static INLINE void sp_dma_row_write(const uint8_t* spmem, uint32_t memaddr,
        uint8_t* dram, uint32_t dram_size, uint32_t dramaddr, uint32_t length)
{
    uint32_t inside = sp_dma_row_inside(dram_size, dramaddr, length);

    memaddr &= 0xff8;
    if (inside <= 0x1000 - memaddr) {
        sp_dma_row_copy(dram + dramaddr, spmem + memaddr, inside);
        return;
    }
    while (inside != 0) {
        uint32_t size = 0x1000 - memaddr;

        if (size > inside)
            size = inside;
        memcpy(dram + dramaddr, spmem + memaddr, size);
        memaddr = (memaddr + size) & 0xff8;
        dramaddr += size;
        inside -= size;
    }
}

#endif
