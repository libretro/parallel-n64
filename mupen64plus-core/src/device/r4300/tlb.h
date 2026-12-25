/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - tlb.h                                                   *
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

#ifndef M64P_DEVICE_R4300_TLB_H
#define M64P_DEVICE_R4300_TLB_H

#include <stddef.h>
#include <stdint.h>

struct r4300_core;

struct tlb_entry
{
   short mask;
   unsigned int vpn2;          /* 27 bits, as EntryHi has them */
   char g;
   unsigned char asid;
   unsigned int pfn_even;
   char c_even;
   char d_even;
   char v_even;
   unsigned int pfn_odd;
   char c_odd;
   char d_odd;
   char v_odd;
   char r;                     /* the region, 0 to 3 */
   //int check_parity_mask;

   unsigned int start_even;
   unsigned int end_even;
   unsigned int phys_even;
   unsigned int start_odd;
   unsigned int end_odd;
   unsigned int phys_odd;
};

struct tlb
{
    struct tlb_entry entries[32];
    unsigned char asid;         /* the address space the LUTs are of, EntryHi's */
    uint32_t LUT_r[0x100000];
    uint32_t LUT_w[0x100000];
};

/* Consecutive pages of the LUTs whose translations go up by a page each;
 * 0 where there is none. */
struct tlb_run
{
    uint32_t page;
    uint32_t count;
    uint32_t read;
    uint32_t write;
};

#define TLB_RUNS         512
#define TLB_RUNS_REGULAR UINT32_C(0xffffffff)

void poweron_tlb(struct tlb* tlb);

/* An entry's pages out of the LUTs and into them, if it is of every address
 * space or of the one they are of. */
void tlb_unmap(struct tlb* tlb, size_t entry);
void tlb_map(struct tlb* tlb, size_t entry);

/* The same, and the code that is compiled of those pages goes and comes back
 * with them. */
void tlb_remove(struct r4300_core* r4300, size_t entry);
void tlb_insert(struct r4300_core* r4300, size_t entry);

/* After EntryHi was given another address space */
void tlb_set_address_space(struct r4300_core* r4300, unsigned char asid);

/* The LUTs for a savestate: TLB_RUNS_REGULAR if they are what mapping the
 * entries one after the other gives, else how many runs they are. Entries
 * that overlap, or did, leave what depends on the order they came in. */
uint32_t tlb_save_luts(const struct tlb* tlb, struct tlb_run runs[TLB_RUNS]);
/* Replaces the entries, and makes the LUTs of them or of the runs. */
void tlb_load_luts(struct tlb* tlb, const struct tlb_entry entries[32], unsigned char asid,
      const struct tlb_run* runs, uint32_t count);

uint32_t virtual_to_physical_address(struct r4300_core* r4300, uint32_t address, int w);

#endif /* M64P_DEVICE_R4300_TLB_H */
