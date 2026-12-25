/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - pure_interp_modes.c                                     *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2015 Nebuleon <nebuleon.fumika@gmail.com>               *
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

/* The interpreter for supervisor and user mode. Kernel mode has every segment
 * and instruction, and nothing in its interpreter looks at the mode: this is
 * the same one again, with the checks the others need. */
#define PURE_INTERP_MODES
#include "pure_interp.c"

/* whether the mode has the 32-bit address: user mode has none of the upper
 * half, and supervisor mode the first half of what the TLB maps there */
static int mode_has_address(uint32_t status, uint32_t address)
{
    return address < UINT32_C(0x80000000)
        || ((status & CP0_STATUS_MODE_MASK) == CP0_STATUS_MODE_S && (address >> 29) == 6);
}

static int64_t mode_resolve_address(struct r4300_core* r4300, uint64_t address, uint32_t align_mask, int store)
{
    const uint32_t status = r4300_cp0_regs(&r4300->cp0)[CP0_STATUS_REG];
    const struct tlb* tlb = &r4300->cp0.tlb;
    int64_t resolved;
    uint32_t page;

    if (address == (uint64_t) (int64_t) (int32_t) address && !mode_has_address(status, (uint32_t) address))
        return cp0_address_error(r4300, address, store);

    resolved = cp0_resolve_address(r4300, address, align_mask, store);
    if (resolved < 0 || !(status & CP0_STATUS_RE))
        return resolved;

    /* Reverse endian: the other end of the doubleword it is in. A miss is one
     * of the address as it was. */
    page = (uint32_t) resolved >> 12;
    if (page >> 18 != 2 && !(store ? tlb->LUT_w[page] : tlb->LUT_r[page]))
        return resolved;
    return resolved ^ (7 & ~align_mask);
}

static uint32_t* mode_fetch(struct r4300_core* r4300, uint32_t address)
{
    const uint32_t status = r4300_cp0_regs(&r4300->cp0)[CP0_STATUS_REG];
    uint32_t* op;

    if (!mode_has_address(status, address))
    {
        unaligned_fetch_exception(r4300, address);
        return NULL;
    }
    op = fast_mem_access(r4300, address);
    if (op != NULL && (status & CP0_STATUS_RE))
        op += (address & 4) ? -1 : 1;
    return op;
}

/* Whether the mode is without the instruction, which has raised the exception
 * for that then */
static int mode_reserves(struct r4300_core* r4300, uint32_t op)
{
    /* the instructions of 64 bits: by major opcode, and by function */
    static const uint32_t major_64[2]   = { UINT32_C(0x0f000000), UINT32_C(0x90903080) };
    static const uint32_t special_64[2] = { UINT32_C(0xf0d00000), UINT32_C(0xdd00f000) };
    uint32_t* cp0_regs    = r4300_cp0_regs(&r4300->cp0);
    const uint32_t status = cp0_regs[CP0_STATUS_REG];
    const uint32_t major  = op >> 26;
    const uint32_t fn     = op & 0x3f;
    uint32_t code;

    if ((major == 0x10 || major == 0x2f) && !(status & CP0_STATUS_CU0))
        code = CP0_CAUSE_EXCCODE_CPU;
    else if (!cp0_addresses_64_bits(status)
            && (((major ? major_64[major >> 5] : special_64[fn >> 5]) >> ((major ? major : fn) & 31)) & 1))
        code = CP0_CAUSE_EXCCODE_RI;
    else
        return 0;

    cp0_regs[CP0_CAUSE_REG] = (cp0_regs[CP0_CAUSE_REG] & ~UINT32_C(0x3000007c)) | code;
    exception_general(r4300);
    return 1;
}

extern int frame_break;

void pure_interp_run_modes(struct r4300_core* r4300)
{
    const uint32_t* cp0_regs    = r4300_cp0_regs(&r4300->cp0);
    struct precomp_instr** pcs = r4300_pc_struct(r4300);

    /* (a branch has yet to go where it does) */
    if (r4300->emumode == EMUMODE_DYNAREC || r4300->delay_slot)
        return;

    while (cp0_outside_kernel(cp0_regs[CP0_STATUS_REG]) && !*r4300_stop(r4300) && !frame_break)
    {
        /* the cached interpreter's PC is in a block after an exception or a
         * jump by way of the interrupt check */
        if (*pcs != &r4300->interp_PC)
        {
            r4300->interp_PC.addr = (*pcs)->addr;
            *pcs = &r4300->interp_PC;
        }
        InterpretOpcode(r4300);
    }

    if (r4300->emumode == EMUMODE_INTERPRETER && *pcs == &r4300->interp_PC)
        generic_jump_to(r4300, r4300->interp_PC.addr);
}
