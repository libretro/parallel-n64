/* test_sp_dma_row -- an SP DMA's rows (device/rcp/rsp/sp_dma_row.h), and
 * the cxd4 RSP's own DMAs (mupen64plus-rsp-cxd4/su.c).
 *
 *  - a row is what copying it byte by byte gives: it wraps in its 4 KiB of
 *    DMEM or IMEM, reads zeros past the installed RDRAM and writes nothing
 *    there, with 4 and 8 MiB;
 *  - a DMA the interpreter does past 8 MiB reads zeros and writes nothing.
 *
 * Built by `make check-core` (top-level Makefile). Exit status 0 on pass.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api/m64p_plugin.h"
#include "device/rcp/rsp/sp_dma_row.h"

#define DRAM_MAX 0x800000u
#define GUARD    0x1000u

/* the interpreter's memories and registers (su.c) */
extern unsigned char *DRAM, *DMEM;
extern unsigned int *CR[16];
void SP_DMA_READ(void);
void SP_DMA_WRITE(void);
RSP_INFO RSP_info;

/* the rest of the plugin's (module.c) */
void message(const char* body) { (void)body; }

static uint8_t* s_dram[2];
static uint32_t s_spmem[2][0x2000 / 4];
static int s_failures;

static void check(int cond, const char* what)
{
    if (cond)
        return;
    ++s_failures;
    fprintf(stderr, "FAIL: %s\n", what);
}

/* host-order words: the byte's place in its word does not matter here, as
 * it is the same in both memories */
static void read_bytes(uint8_t* spmem, uint32_t memaddr, const uint8_t* dram, uint32_t size, uint32_t dramaddr, uint32_t length)
{
    uint32_t i;

    for (i = 0; i < length; ++i)
        spmem[(memaddr + i) & 0xfff] = (dramaddr + i < size) ? dram[dramaddr + i] : 0;
}

static void write_bytes(const uint8_t* spmem, uint32_t memaddr, uint8_t* dram, uint32_t size, uint32_t dramaddr, uint32_t length)
{
    uint32_t i;

    for (i = 0; i < length; ++i)
        if (dramaddr + i < size)
            dram[dramaddr + i] = spmem[(memaddr + i) & 0xfff];
}

static uint32_t next(void)
{
    static uint32_t state = 1;

    state = state * 1664525u + 1013904223u;
    return state >> 8;
}

static void test_rows(void)
{
    uint8_t* mem[2];
    unsigned n;

    mem[0] = (uint8_t*)s_spmem[0];
    mem[1] = (uint8_t*)s_spmem[1];
    for (n = 0; n < 0x1000; ++n)
        mem[0][n] = mem[1][n] = (uint8_t)next();

    for (n = 0; n < 40000; ++n)
    {
        uint32_t size = (n & 1) ? DRAM_MAX : DRAM_MAX / 2;
        uint32_t memaddr = next() & 0xff8;
        uint32_t length = ((next() & ((n & 4) ? 0xfff : 0x7f)) | 7) + 1;
        uint32_t dramaddr = (n % 3 == 0) ? size - 0x800 + (next() & 0xff8) : next() & 0xfffff8;

        if (n & 2)
        {
            read_bytes(mem[0], memaddr, s_dram[0], size, dramaddr, length);
            sp_dma_row_read(mem[1], memaddr, s_dram[1], size, dramaddr, length);
            if (memcmp(mem[0], mem[1], 0x1000) != 0)
            {
                check(0, "a row read is not what its bytes give");
                return;
            }
        }
        else
        {
            write_bytes(mem[0], memaddr, s_dram[0], size, dramaddr, length);
            sp_dma_row_write(mem[1], memaddr, s_dram[1], size, dramaddr, length);
        }
        mem[0][n & 0xfff] = mem[1][n & 0xfff] = (uint8_t)next();
    }
    check(memcmp(s_dram[0], s_dram[1], DRAM_MAX + GUARD) == 0, "rows written are not what their bytes give");
}

static void test_interpreter(void)
{
    static unsigned int regs[8];
    uint8_t* guard = s_dram[0] + DRAM_MAX;
    unsigned i;
    int ok = 1;

    RSP_info.SP_MEM_ADDR_REG = &regs[0];
    RSP_info.SP_DRAM_ADDR_REG = &regs[1];
    RSP_info.SP_RD_LEN_REG = &regs[2];
    RSP_info.SP_WR_LEN_REG = &regs[3];
    RSP_info.SP_STATUS_REG = &regs[4];
    RSP_info.SP_DMA_BUSY_REG = &regs[6];
    CR[0] = &regs[0];
    CR[1] = &regs[1];
    DRAM = s_dram[0];
    DMEM = (unsigned char*)s_spmem[0];
    memset(s_dram[0] + DRAM_MAX - 8, 0x11, 8);
    memset(guard, 0x22, GUARD);
    memset(s_spmem[0], 0x33, sizeof(s_spmem[0]));

    /* 16 bytes, the last 8 of RDRAM and the 8 after them */
    regs[0] = 0;
    regs[1] = DRAM_MAX - 8;
    regs[2] = 15;
    SP_DMA_READ();
    for (i = 0; i < 16; ++i)
        if (DMEM[i] != (i < 8 ? 0x11 : 0))
            ok = 0;
    check(ok, "cxd4: a DMA past RDRAM does not read zeros");

    regs[0] = 0x100;
    regs[1] = DRAM_MAX - 8;
    regs[3] = 15;
    SP_DMA_WRITE();
    for (ok = 1, i = 0; i < GUARD; ++i)
        if (guard[i] != 0x22)
            ok = 0;
    check(ok && guard[-1] == 0x33, "cxd4: a DMA past RDRAM writes there");
}

int main(void)
{
    unsigned i;

    for (i = 0; i < 2; ++i)
        s_dram[i] = (uint8_t*)calloc(1, DRAM_MAX + GUARD);
    if (s_dram[0] == NULL || s_dram[1] == NULL)
        return 1;
    for (i = 0; i < DRAM_MAX; ++i)
        s_dram[0][i] = s_dram[1][i] = (uint8_t)(i * 7 + (i >> 11));

    test_rows();
    test_interpreter();
    free(s_dram[0]);
    free(s_dram[1]);

    if (s_failures)
    {
        fprintf(stderr, "test_sp_dma_row: %d failure(s)\n", s_failures);
        return 1;
    }
    printf("test_sp_dma_row: all checks passed\n");
    return 0;
}
