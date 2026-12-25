/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - tlb.c                                                   *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2002 Hacktarux                                          *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.          *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include "tlb.h"
extern unsigned int IgnoreTLBExceptions;

#include "api/m64p_types.h"
#include "device/aleck64/aleck64.h"
#include "device/r4300/r4300_core.h"
#include "device/rdram/rdram.h"

#include <encodings/xxh3.h>

#include <assert.h>
#include <string.h>

extern unsigned int r4300_jit_backend;

void poweron_tlb(struct tlb* tlb)
{
    /* clear TLB entries */
    memset(tlb->entries, 0, 32 * sizeof(tlb->entries[0]));
    tlb->asid = 0;
    memset(tlb->LUT_r, 0, 0x100000 * sizeof(tlb->LUT_r[0]));
    memset(tlb->LUT_w, 0, 0x100000 * sizeof(tlb->LUT_w[0]));
}

/* The page after the last one of [start, end). (Counting addresses instead
 * would never end at the top of the address space.) */
static uint32_t tlb_end_page(uint32_t start, uint32_t end)
{
    return (start < end) ? ((end - 1) >> 12) + 1 : start >> 12;
}

static void tlb_unmap_pages(struct tlb* tlb, uint32_t start, uint32_t end, int dirty)
{
    uint32_t page = start >> 12;
    uint32_t last = tlb_end_page(start, end);
    size_t size   = (last - page) * sizeof(tlb->LUT_r[0]);

    memset(&tlb->LUT_r[page], 0, size);
    if (dirty)
        memset(&tlb->LUT_w[page], 0, size);
}

static int tlb_in_address_space(const struct tlb* tlb, const struct tlb_entry* e)
{
    return e->g || e->asid == tlb->asid;
}

void tlb_unmap(struct tlb* tlb, size_t entry)
{
    const struct tlb_entry* e;

    assert(entry < 32);
    e = &tlb->entries[entry];
    if (!tlb_in_address_space(tlb, e))
        return;

    if (e->v_even)
        tlb_unmap_pages(tlb, e->start_even, e->end_even, e->d_even);
    if (e->v_odd)
        tlb_unmap_pages(tlb, e->start_odd, e->end_odd, e->d_odd);
}

/* What a valid half of an entry has in the LUTs for its first page, 0 if
 * it maps none.
 *
 * The LUT marks valid entries with bit31, which normal physicals
 * (< 0x20000000) never carry and the callers' 0x1ffffffc mask strips.
 * Aleck64 games TLB-map the arcade bus at real physicals >= 0x80000000
 * (the board SDRAM aliases from 0x80000000 up), which that convention
 * cannot represent, so mark validity with bit0 there and hand back true
 * physical addresses. Consumers mask the entry with 0xFFFFF000, so both
 * markers vanish; the ari64 mirror splits on the same condition (see
 * tlb_page_host_map). */
static uint32_t tlb_first_page(uint32_t start, uint32_t end, uint32_t phys)
{
    if (start >= end || (start >= 0x80000000 && end < 0xC0000000))
        return 0;
    /* aleck64 games map SDRAM/IO up there, and some (mayjin3) also map
     * pages at other high physicals the real bus just lets through */
    if (g_aleck64_enabled)
        return UINT32_C(0x1) | (phys + 0xFFF);
    return (phys < 0x20000000) ? UINT32_C(0x80000000) | (phys + 0xFFF) : 0;
}

static void tlb_map_pages(struct tlb* tlb, uint32_t start, uint32_t end,
      uint32_t phys, int dirty)
{
    uint32_t page;
    uint32_t last  = tlb_end_page(start, end);
    uint32_t first = tlb_first_page(start, end, phys);

    if (first == 0)
        return;
    for (page = start >> 12; page < last; page++, first += 0x1000)
    {
        tlb->LUT_r[page] = first;
        if (dirty)
            tlb->LUT_w[page] = first;
    }
}

void tlb_map(struct tlb* tlb, size_t entry)
{
    const struct tlb_entry* e;

    assert(entry < 32);
    e = &tlb->entries[entry];
    if (!tlb_in_address_space(tlb, e))
        return;

    if (e->v_even)
        tlb_map_pages(tlb, e->start_even, e->end_even, e->phys_even, e->d_even);
    if (e->v_odd)
        tlb_map_pages(tlb, e->start_odd, e->end_odd, e->phys_odd, e->d_odd);
}

/* The memory of a page that the LUT has, if it is any that code may be
 * changed in */
static const uint32_t* tlb_page_memory(struct r4300_core* r4300, uint32_t lut)
{
    if (lut == 0)
        return NULL;
    if (g_aleck64_enabled && lut >= UINT32_C(0x80000000))
        return (lut <= UINT32_C(0xc07fffff)) ? aleck64_fast_mem(lut & UINT32_C(0xfffff000)) : NULL;
    lut &= UINT32_C(0x1ffff000);
    return (lut < r4300->rdram->dram_size) ? &r4300->rdram->dram[lut / 4] : NULL;
}

/* Blocks are by virtual page. One whose page goes is not valid any more, and
 * keeps a hash of the memory it was compiled from, if it was up to date. */
static void tlb_blocks_leave(struct r4300_core* r4300, uint32_t start, uint32_t end)
{
    struct cached_interp* const cinterp = &r4300->cached_interp;
    uint32_t page;

    for (page = start >> 12; page <= end >> 12; page++)
    {
        const uint32_t lut = r4300->cp0.tlb.LUT_r[page];
        const uint32_t* memory;

        if (cinterp->blocks[page] == NULL)
            continue;
        memory = tlb_page_memory(r4300, lut);
        cinterp->blocks[page]->xxhash = (memory != NULL && !cinterp->invalid_code[page]
                && !cinterp->invalid_code[lut >> 12] && !cinterp->invalid_code[(lut >> 12) + 0x20000])
            ? xxh3_64(memory, 0x1000, 0)
            : 0;
        cinterp->invalid_code[page] = 1;
    }
}

/* One whose page comes is valid again if that is the memory */
static void tlb_blocks_return(struct r4300_core* r4300, uint32_t start, uint32_t end)
{
    struct cached_interp* const cinterp = &r4300->cached_interp;
    uint32_t page;

    for (page = start >> 12; page <= end >> 12; page++)
    {
        const uint32_t* memory;

        if (cinterp->blocks[page] == NULL || cinterp->blocks[page]->xxhash == 0)
            continue;
        memory = tlb_page_memory(r4300, r4300->cp0.tlb.LUT_r[page]);
        if (memory != NULL && cinterp->blocks[page]->xxhash == xxh3_64(memory, 0x1000, 0))
            cinterp->invalid_code[page] = 0;
    }
}

static int tlb_is_of_ari64(const struct r4300_core* r4300)
{
#ifdef NEW_DYNAREC
    return r4300->emumode == EMUMODE_DYNAREC && r4300_jit_backend == R4300_JIT_ARI64;
#else
    (void)r4300;
    return 0;
#endif
}

void tlb_remove(struct r4300_core* r4300, size_t entry)
{
    struct tlb* const tlb = &r4300->cp0.tlb;
    const struct tlb_entry* const e = &tlb->entries[entry];

    if (!tlb_in_address_space(tlb, e))
        return;
    if (tlb_is_of_ari64(r4300))
    {
#ifdef NEW_DYNAREC
        if (e->v_even)
            new_dynarec_unmap_pages(e->start_even, e->end_even);
        if (e->v_odd)
            new_dynarec_unmap_pages(e->start_odd, e->end_odd);
#endif
    }
    else if (r4300->emumode != EMUMODE_PURE_INTERPRETER)
    {
        if (e->v_even)
            tlb_blocks_leave(r4300, e->start_even, e->end_even);
        if (e->v_odd)
            tlb_blocks_leave(r4300, e->start_odd, e->end_odd);
    }
    tlb_unmap(tlb, entry);
}

void tlb_insert(struct r4300_core* r4300, size_t entry)
{
    struct tlb* const tlb = &r4300->cp0.tlb;
    const struct tlb_entry* const e = &tlb->entries[entry];

    if (!tlb_in_address_space(tlb, e))
        return;
    tlb_map(tlb, entry);
    if (tlb_is_of_ari64(r4300))
    {
#ifdef NEW_DYNAREC
        if (e->v_even)
            new_dynarec_map_pages(e->start_even, e->end_even);
        if (e->v_odd)
            new_dynarec_map_pages(e->start_odd, e->end_odd);
#endif
    }
    else if (r4300->emumode != EMUMODE_PURE_INTERPRETER)
    {
        if (e->v_even)
            tlb_blocks_return(r4300, e->start_even, e->end_even);
        if (e->v_odd)
            tlb_blocks_return(r4300, e->start_odd, e->end_odd);
    }
}

void tlb_set_address_space(struct r4300_core* r4300, unsigned char asid)
{
    struct tlb* const tlb = &r4300->cp0.tlb;
    size_t i;

    for (i = 0; i < 32; i++)
        if (!tlb->entries[i].g)
            tlb_remove(r4300, i);
    tlb->asid = asid;
    for (i = 0; i < 32; i++)
        if (!tlb->entries[i].g)
            tlb_insert(r4300, i);
}

/* Adds the runs of the pages in [start, end). Returns whether they are the
 * one that mapping the half gives. */
static int tlb_save_pages(const struct tlb* tlb, uint32_t start, uint32_t end,
      uint32_t phys, int dirty, struct tlb_run runs[TLB_RUNS], uint32_t* count)
{
    uint32_t page  = start >> 12;
    uint32_t last  = tlb_end_page(start, end);
    uint32_t first = tlb_first_page(start, end, phys);
    int regular    = 1;

    while (page < last)
    {
        uint32_t read  = tlb->LUT_r[page];
        uint32_t write = tlb->LUT_w[page];
        uint32_t n     = 1;

        while (page + n < last
                && tlb->LUT_r[page + n] == (read  ? read  + (n << 12) : 0)
                && tlb->LUT_w[page + n] == (write ? write + (n << 12) : 0))
            n++;
        if (page != start >> 12 || page + n != last
                || read != first || write != (dirty ? first : 0))
            regular = 0;
        if (*count < TLB_RUNS)
        {
            runs[*count].page  = page;
            runs[*count].count = n;
            runs[*count].read  = read;
            runs[*count].write = write;
        }
        ++*count;
        page += n;
    }
    return regular;
}

uint32_t tlb_save_luts(const struct tlb* tlb, struct tlb_run runs[TLB_RUNS])
{
    uint32_t count = 0;
    int regular    = 1;
    size_t i;

    /* a page is only mapped inside an entry that is valid now */
    for (i = 0; i < 32; i++)
    {
        const struct tlb_entry* e = &tlb->entries[i];
        if (!tlb_in_address_space(tlb, e))
            continue;
        if (e->v_even)
            regular &= tlb_save_pages(tlb, e->start_even, e->end_even,
                    e->phys_even, e->d_even, runs, &count);
        if (e->v_odd)
            regular &= tlb_save_pages(tlb, e->start_odd, e->end_odd,
                    e->phys_odd, e->d_odd, runs, &count);
    }
    /* (more runs than there is room for take entries overlapping by
     * hundreds of holes; what the entries give is the best there is) */
    return (regular || count > TLB_RUNS) ? TLB_RUNS_REGULAR : count;
}

void tlb_load_luts(struct tlb* tlb, const struct tlb_entry entries[32], unsigned char asid,
      const struct tlb_run* runs, uint32_t count)
{
    size_t i;

    for (i = 0; i < 32; i++)
    {
        const struct tlb_entry* e = &tlb->entries[i];
        if (e->v_even)
            tlb_unmap_pages(tlb, e->start_even, e->end_even, 1);
        if (e->v_odd)
            tlb_unmap_pages(tlb, e->start_odd, e->end_odd, 1);
    }
    memcpy(tlb->entries, entries, sizeof(tlb->entries));
    tlb->asid = asid;

    if (count > TLB_RUNS)
    {
        for (i = 0; i < 32; i++)
            tlb_map(tlb, i);
        return;
    }
    for (i = 0; i < count; i++)
    {
        uint32_t n;
        for (n = 0; n < runs[i].count && runs[i].page + n < 0x100000; n++)
        {
            tlb->LUT_r[runs[i].page + n] = runs[i].read  ? runs[i].read  + (n << 12) : 0;
            tlb->LUT_w[runs[i].page + n] = runs[i].write ? runs[i].write + (n << 12) : 0;
        }
    }
}

uint32_t virtual_to_physical_address(struct r4300_core* r4300, uint32_t address, int w)
{
    const struct tlb* tlb = &r4300->cp0.tlb;
    unsigned int addr = address >> 12;

    /* ari64 verification of its memory_map mirror; only valid when ari64 is the
     * active dynarec, and only for rdram-backed pages (aleck64 pages use true
     * physicals and sdram backing, see tlb_page_host_map). */
    if (r4300_jit_backend == R4300_JIT_ARI64 && r4300->emumode == EMUMODE_DYNAREC
        && !g_aleck64_enabled)
    {
#ifdef NEW_DYNAREC
        intptr_t map = r4300->new_dynarec_hot_state.memory_map[addr];
        if ((tlb->LUT_w[addr]) && (w == 1))
        {
            assert(map == (((uintptr_t)r4300->rdram->dram + (uintptr_t)((tlb->LUT_w[addr] & 0xFFFFF000) - 0x80000000) - (address & 0xFFFFF000)) >> 2));
        }
        else if ((tlb->LUT_r[addr]) && (w == 0))
        {
            assert((map&~WRITE_PROTECT) == (((uintptr_t)r4300->rdram->dram + (uintptr_t)((tlb->LUT_r[addr] & 0xFFFFF000) - 0x80000000) - (address & 0xFFFFF000)) >> 2));
            if (map & WRITE_PROTECT)
            {
                assert(tlb->LUT_w[addr] == 0);
            }
        }
        else {
            assert(map < 0);
        }
#endif
    }

    if (w == 1)
    {
        if (tlb->LUT_w[addr])
            return (tlb->LUT_w[addr] & UINT32_C(0xFFFFF000)) | (address & UINT32_C(0xFFF));
    }
    else
    {
        if (tlb->LUT_r[addr])
            return (tlb->LUT_r[addr] & UINT32_C(0xFFFFF000)) | (address & UINT32_C(0xFFF));
    }
    //printf("tlb exception !!! @ %x, %x, add:%x\n", address, w, r4300->pc->addr);
    //getchar();

    if (r4300_jit_backend == R4300_JIT_ARI64)
    {
        if(IgnoreTLBExceptions == 0) {
            /* False, Default Behaviour */
            TLB_refill_exception(r4300, address, w);
        } else if(IgnoreTLBExceptions == 1) {
            /* OnlyNotEnabled */
            if(r4300->emumode == EMUMODE_DYNAREC)
            {
#ifdef NEW_DYNAREC
                if(using_tlb)
                {
                    TLB_refill_exception(r4300, address, w);
                }
#else
                TLB_refill_exception(r4300, address, w);
#endif
            } else {
                TLB_refill_exception(r4300, address, w);
            }
        } else if(IgnoreTLBExceptions == 2)
        {
            /* AlwaysIgnoreTLB */
            /* Use-case GdbStub... */
        }
    }
    else
    {
        if(IgnoreTLBExceptions == 2)
        {
            /* AlwaysIgnoreTLB */
            /* Use-case for Interpreter-only GdbStub... */
        } else {
            TLB_refill_exception(r4300, address, w);
        }
    }

    //return 0x80000000;
    return 0x00000000;
}
