/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - cp0.c                                                   *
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

#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "cp0.h"
#include "device/aleck64/aleck64.h"
#include "r4300_core.h"
#include "new_dynarec/new_dynarec.h"
#include "recomp.h"

#ifdef COMPARE_CORE
#include "api/debugger.h"
#endif

#ifdef DBG
#include "debugger/dbg_debugger.h"
#endif

/* global functions */
void init_cp0(struct cp0* cp0, unsigned int count_per_op, unsigned int count_per_op_denom_pot, struct new_dynarec_hot_state* new_dynarec_hot_state, const struct interrupt_handler* interrupt_handlers)
{
    /* ari64 multiplies its emitted cycle adjustments by count_per_op alone -
     * CLOCK_DIVIDER is that field verbatim - and has nowhere to apply the
     * fractional denominator, which only cp0_update_count's PC-delta path
     * knows about.  With a nonzero denominator every other core therefore
     * advances COUNT at count_per_op/2^pot per instruction while ari64
     * advances it at count_per_op, running the guest clock 2^pot times fast
     * against a video interface and an RSP that are paced by it.
     *
     * Fold the denominator into the integer rate for this backend and clear
     * it, so every consumer works from one rate.  Rounding up keeps the
     * minimum at one count per instruction; a rate of zero would stop COUNT
     * entirely and no interrupt would ever come due.  Nothing changes for
     * the default configuration, where the denominator is zero. */
    if (r4300_jit_backend == R4300_JIT_ARI64 && count_per_op_denom_pot != 0) {
        count_per_op = (count_per_op + (1u << count_per_op_denom_pot) - 1)
                     >> count_per_op_denom_pot;
        if (count_per_op == 0) {
            count_per_op = 1;
        }
        count_per_op_denom_pot = 0;
    }

    cp0->count_per_op = count_per_op;
    cp0->count_per_op_denom_pot = count_per_op_denom_pot;
    /* Always store the ari64 hot-state pointer; accessors gate its use. */
    cp0->new_dynarec_hot_state = new_dynarec_hot_state;

    memcpy(cp0->interrupt_handlers, interrupt_handlers, CP0_INTERRUPT_HANDLERS_COUNT*sizeof(*interrupt_handlers));
}

void poweron_cp0(struct cp0* cp0)
{
    uint32_t* cp0_regs;
    unsigned int* cp0_next_interrupt;
    int* cp0_cycle_count;

    cp0_regs = r4300_cp0_regs(cp0);
    cp0_next_interrupt = r4300_cp0_next_interrupt(cp0);
    cp0_cycle_count = r4300_cp0_cycle_count(cp0);

    memset(cp0_regs, 0, CP0_REGS_COUNT * sizeof(cp0_regs[0]));
    cp0_regs[CP0_RANDOM_REG] = UINT32_C(31);
    cp0_regs[CP0_STATUS_REG]= UINT32_C(0x34000000);
    cp0_regs[CP0_CONFIG_REG]= UINT32_C(0x6e463);
    cp0_regs[CP0_PREVID_REG] = UINT32_C(0xb22);
    cp0_regs[CP0_COUNT_REG] = UINT32_C(0x5000);
    cp0_regs[CP0_CAUSE_REG] = UINT32_C(0x5c);
    cp0_regs[CP0_CONTEXT_REG] = UINT32_C(0x7ffff0);
    cp0_regs[CP0_EPC_REG] = UINT32_C(0xffffffff);
    cp0_regs[CP0_BADVADDR_REG] = UINT32_C(0xffffffff);
    cp0_regs[CP0_ERROREPC_REG] = UINT32_C(0xffffffff);
    cp0_regs[CP0_LLADDR_REG] = UINT32_C(0xffffffff);

    /* XXX: clarify what is done on poweron, in soft_reset and in execute... */
    cp0->interrupt_unsafe_state = 0;
    *cp0_next_interrupt = 0;
    *cp0_cycle_count = 0;
    cp0->last_addr = UINT32_C(0xbfc00000);

    init_interrupt(cp0);

    poweron_tlb(&cp0->tlb);
}


/* ari64 keeps the live CP0 regs/latch/cycle_count in its hot state; the
 * interpreters and Hacktarux use the cp0 struct fields. Dispatch on the
 * selected backend (globals, since cp0 has no emumode of its own). */
extern unsigned int r4300_emumode;
extern unsigned int r4300_jit_backend;

static int cp0_uses_ari64_hot_state(struct cp0* cp0)
{
    return (cp0->new_dynarec_hot_state != NULL)
        && (r4300_emumode == EMUMODE_DYNAREC)
        && (r4300_jit_backend == R4300_JIT_ARI64);
}

uint32_t* r4300_cp0_regs(struct cp0* cp0)
{
    return cp0_uses_ari64_hot_state(cp0)
        ? cp0->new_dynarec_hot_state->cp0_regs
        : cp0->regs;
}

uint64_t* r4300_cp0_latch(struct cp0* cp0)
{
    return cp0_uses_ari64_hot_state(cp0)
        ? &cp0->new_dynarec_hot_state->cp0_latch
        : &cp0->latch;
}

uint32_t* r4300_cp0_last_addr(struct cp0* cp0)
{
    return &cp0->last_addr;
}

unsigned int* r4300_cp0_next_interrupt(struct cp0* cp0)
{
    return &cp0->next_interrupt;
}

int* r4300_cp0_cycle_count(struct cp0* cp0)
{
    return cp0_uses_ari64_hot_state(cp0)
        ? &cp0->new_dynarec_hot_state->cycle_count
        : &cp0->cycle_count;
}


int check_cop1_unusable(struct r4300_core* r4300)
{
    uint32_t* cp0_regs = r4300_cp0_regs(&r4300->cp0);

    if (!(cp0_regs[CP0_STATUS_REG] & CP0_STATUS_CU1))
    {
        /* Only ExcCode and CE belong to this exception.  IP holds the
         * interrupt lines the RCP is asserting right now; assigning the
         * register whole erased any that were pending, and with no device
         * left to re-assert them the interrupt was simply lost. */
        cp0_regs[CP0_CAUSE_REG] = (cp0_regs[CP0_CAUSE_REG] & ~UINT32_C(0x3000007c))
                                | CP0_CAUSE_EXCCODE_CPU | CP0_CAUSE_CE1;
        exception_general(r4300);
        return 1;
    }
    return 0;
}

int check_cop2_unusable(struct r4300_core* r4300)
{
    uint32_t* cp0_regs = r4300_cp0_regs(&r4300->cp0);

    if (!(cp0_regs[CP0_STATUS_REG] & CP0_STATUS_CU2))
    {
        cp0_regs[CP0_CAUSE_REG] = (cp0_regs[CP0_CAUSE_REG] & ~UINT32_C(0x3000007c))
                                | CP0_CAUSE_EXCCODE_CPU | CP0_CAUSE_CE2;
        exception_general(r4300);
        return 1;
    }
    return 0;
}

uint32_t cp0_random_index(const uint32_t* cp0_regs, unsigned int count_per_op)
{
    uint32_t wired = cp0_regs[CP0_WIRED_REG];

    if (count_per_op == 0)
        count_per_op = 1;
    /* it counts down to Wired: past the entries, all the way round */
    if (wired >= 32)
        return (cp0_regs[CP0_COUNT_REG] / count_per_op) % 64;
    return (cp0_regs[CP0_COUNT_REG] / count_per_op) % (32 - wired) + wired;
}

void cp0_update_count(struct r4300_core* r4300)
{
    struct cp0* cp0 = &r4300->cp0;
    uint32_t* cp0_regs = r4300_cp0_regs(cp0);

    /* ari64, when it is the active dynarec, maintains COUNT from its hot-state
     * cycle counter; every other path (interpreters, and the Hacktarux dynarec)
     * derives it from the PC delta. */
    if (!(r4300->emumode == EMUMODE_DYNAREC && r4300_jit_backend == R4300_JIT_ARI64))
    {
        /* (signed: a branch in a branch's delay slot leaves PC behind) */
        uint32_t count = (uint32_t)((int32_t)(*r4300_pc(r4300) - cp0->last_addr) >> 2) * cp0->count_per_op;
        if (r4300->cp0.count_per_op_denom_pot) {
            count += (1 << r4300->cp0.count_per_op_denom_pot) - 1;
            count = (uint32_t)((int32_t)count >> r4300->cp0.count_per_op_denom_pot);
        }
        cp0_regs[CP0_COUNT_REG] += count;
        *r4300_cp0_cycle_count(cp0) += count;
        cp0->last_addr = *r4300_pc(r4300);
    }
    else
        cp0_regs[CP0_COUNT_REG] = *r4300_cp0_next_interrupt(cp0) + *r4300_cp0_cycle_count(cp0);

#ifdef COMPARE_CORE
   if (r4300->delay_slot)
     CoreCompareCallback();
#endif
}

static void exception_epilog(struct r4300_core* r4300)
{
    int in_dynarec = (r4300->emumode == EMUMODE_DYNAREC);
#ifdef HAVE_DYNAREC_HACKTARUX
    int hacktarux_dynarec_active =
        in_dynarec && (r4300_jit_backend == R4300_JIT_HACKTARUX);
#else
    int hacktarux_dynarec_active = 0;
#endif
    int do_epilog;

#if !defined(NO_ASM) && defined(HAVE_DYNAREC_HACKTARUX)
    /* Hacktarux dynarec: jump back into generated code (unless it was running
     * the interpreter fallback for this block). */
    if (hacktarux_dynarec_active)
    {
        dyna_jump();
        if (!r4300->recomp.dyna_interp) { r4300->delay_slot = 0; }
    }
#endif

    /* Run the interpreter-style epilog when not executing in active JIT code.
     * Hacktarux: when not in dynarec, or when the block fell back to the
     * interpreter (recomp.dyna_interp). ari64: only when not in dynarec
     * (it has no interpreter-fallback flag). */
    if (hacktarux_dynarec_active)
        do_epilog = !in_dynarec || r4300->recomp.dyna_interp;
    else
        do_epilog = !in_dynarec;

    if (do_epilog)
    {
        r4300->recomp.dyna_interp = 0;
        if (r4300->delay_slot)
        {
            r4300->skip_jump = *r4300_pc(r4300);
            *r4300_cp0_next_interrupt(&r4300->cp0) = 0;
            *r4300_cp0_cycle_count(&r4300->cp0) = 0;
        }
    }
}


/* The registers that hold the address of a TLB or address error. XContext's
 * upper half is not kept: its region bits, 31 and 32, are the same for a
 * 32-bit address, and nothing here writes its PTEBase. */
void cp0_bad_address(uint32_t* cp0_regs, uint32_t address)
{
    cp0_regs[CP0_BADVADDR_REG] = address;
    cp0_regs[CP0_CONTEXT_REG] = (cp0_regs[CP0_CONTEXT_REG] & UINT32_C(0xFF80000F))
        | ((address >> 9) & UINT32_C(0x007FFFF0));
    cp0_regs[CP0_XCONTEXT_REG] = (address & UINT32_C(0x80000000))
        | (((uint32_t)((int32_t)address >> 9)) & UINT32_C(0x7FFFFFF0));
}

/* The CPU was sent to an address that is not of a word: the error is that of
 * fetching there, after the jump and its delay slot. */
void unaligned_fetch_exception(struct r4300_core* r4300, uint32_t address)
{
    uint32_t* cp0_regs = r4300_cp0_regs(&r4300->cp0);

    cp0_bad_address(cp0_regs, address);
    cp0_regs[CP0_CAUSE_REG] = (cp0_regs[CP0_CAUSE_REG] & ~UINT32_C(0x3000007c))
        | CP0_CAUSE_EXCCODE_ADEL;
    if (!(cp0_regs[CP0_STATUS_REG] & CP0_STATUS_EXL))
    {
        cp0_regs[CP0_EPC_REG] = address;
        cp0_regs[CP0_CAUSE_REG] &= ~CP0_CAUSE_BD;
    }
    cp0_regs[CP0_STATUS_REG] |= CP0_STATUS_EXL;

    generic_jump_to(r4300, (cp0_regs[CP0_STATUS_REG] & CP0_STATUS_BEV)
        ? UINT32_C(0xbfc00380) : UINT32_C(0x80000180));
    r4300->cp0.last_addr = *r4300_pc(r4300);
    exception_epilog(r4300);
}

/* Whether KX, SX or UX is set, whichever is of the mode the CPU is in */
static int cp0_addresses_64_bits(uint32_t status)
{
    if ((status & (CP0_STATUS_EXL | CP0_STATUS_ERL)) || !(status & UINT32_C(0x18)))
        return (status & UINT32_C(0x80)) != 0;
    return (status & ((status & UINT32_C(0x10)) ? UINT32_C(0x20) : UINT32_C(0x40))) != 0;
}

void TLB_refill_exception(struct r4300_core* r4300, uint32_t address, int w)
{
    uint32_t* cp0_regs = r4300_cp0_regs(&r4300->cp0);
    const uint32_t status = cp0_regs[CP0_STATUS_REG];
    int usual_handler = 0, i, exl;

    if (r4300->emumode != EMUMODE_DYNAREC && w != 2) {
        cp0_update_count(r4300);
    }

    /* a store to a page that can be read is one to a page not dirty */
    cp0_regs[CP0_CAUSE_REG] = (cp0_regs[CP0_CAUSE_REG] & ~UINT32_C(0x3000007c))
        | ((w != 1)
            ? CP0_CAUSE_EXCCODE_TLBL
            : r4300->cp0.tlb.LUT_r[address >> 12]
            ? CP0_CAUSE_EXCCODE_MOD
            : CP0_CAUSE_EXCCODE_TLBS);

    cp0_bad_address(cp0_regs, address);
    /* the address space the miss was in stays */
    cp0_regs[CP0_ENTRYHI_REG] = (address & UINT32_C(0xFFFFE000))
        | (cp0_regs[CP0_ENTRYHI_REG] & UINT32_C(0xFF));

    /* A miss taken inside a handler (EXL already set) goes to the general
     * vector and leaves EPC and BD alone, so the handler's own ERET still
     * returns where the first exception was taken. */
    exl = (status & CP0_STATUS_EXL) != 0;
    if (exl)
    {
        generic_jump_to(r4300, UINT32_C(0x80000180));
    }
    else
    {
        if (r4300->emumode != EMUMODE_PURE_INTERPRETER)
        {
            cp0_regs[CP0_EPC_REG] = (w != 2)
                ? *r4300_pc(r4300)
                : address;
        }
        else {
            cp0_regs[CP0_EPC_REG] = *r4300_pc(r4300);
        }

        cp0_regs[CP0_CAUSE_REG] &= ~CP0_CAUSE_BD;
        cp0_regs[CP0_STATUS_REG] |= CP0_STATUS_EXL;

        if (address >= UINT32_C(0x80000000) && address < UINT32_C(0xc0000000)) {
            usual_handler = 1;
        }

        for (i = 0; i < 32; i++)
        {
            if (/*r4300->cp0.tlb.entries[i].v_even &&*/ address >= r4300->cp0.tlb.entries[i].start_even &&
                    address <= r4300->cp0.tlb.entries[i].end_even) {
                usual_handler = 1;
            }
            if (/*r4300->cp0.tlb.entries[i].v_odd &&*/ address >= r4300->cp0.tlb.entries[i].start_odd &&
                    address <= r4300->cp0.tlb.entries[i].end_odd) {
                usual_handler = 1;
            }
        }

        generic_jump_to(r4300, (usual_handler)
                ? UINT32_C(0x80000180)
                : cp0_addresses_64_bits(status)
                ? UINT32_C(0x80000080)
                : UINT32_C(0x80000000));
    }

    if (!exl)
    {
        if (r4300->delay_slot == 1 || r4300->delay_slot == 3)
        {
            cp0_regs[CP0_CAUSE_REG] |= CP0_CAUSE_BD;
            cp0_regs[CP0_EPC_REG] -= 4;
        }
        else
        {
            cp0_regs[CP0_CAUSE_REG] &= ~CP0_CAUSE_BD;
        }
        if (w != 2) {
            cp0_regs[CP0_EPC_REG] -= 4;
        }
    }

    r4300->cp0.last_addr = *r4300_pc(r4300);

    exception_epilog(r4300);
}

void exception_general(struct r4300_core* r4300)
{
    uint32_t* cp0_regs = r4300_cp0_regs(&r4300->cp0);

    cp0_update_count(r4300);

    /* An exception taken inside a handler (EXL already set) keeps the
     * handler's EPC and BD, so its own ERET still returns where the first
     * exception was taken. */
    if (!(cp0_regs[CP0_STATUS_REG] & CP0_STATUS_EXL))
    {
        cp0_regs[CP0_EPC_REG] = *r4300_pc(r4300);

        if (r4300->delay_slot == 1 || r4300->delay_slot == 3)
        {
            cp0_regs[CP0_CAUSE_REG] |= CP0_CAUSE_BD;
            cp0_regs[CP0_EPC_REG] -= 4;
        }
        else
        {
            cp0_regs[CP0_CAUSE_REG] &= ~CP0_CAUSE_BD;
        }
    }
    cp0_regs[CP0_STATUS_REG] |= CP0_STATUS_EXL;

    /* BEV selects the bootstrap vectors in the PIF ROM */
    generic_jump_to(r4300, (cp0_regs[CP0_STATUS_REG] & CP0_STATUS_BEV)
        ? UINT32_C(0xbfc00380) : UINT32_C(0x80000180));

    r4300->cp0.last_addr = *r4300_pc(r4300);

    exception_epilog(r4300);
}

uint32_t cp0_return_from_exception(struct r4300_core* r4300)
{
    uint32_t* cp0_regs = r4300_cp0_regs(&r4300->cp0);

    /* An error exception (reset, NMI) returns through ErrorEPC and clears
     * ERL; any other exception returns through EPC and clears EXL. */
    if (cp0_regs[CP0_STATUS_REG] & CP0_STATUS_ERL)
    {
        cp0_regs[CP0_STATUS_REG] &= ~CP0_STATUS_ERL;
        return cp0_regs[CP0_ERROREPC_REG];
    }

    cp0_regs[CP0_STATUS_REG] &= ~CP0_STATUS_EXL;
    return cp0_regs[CP0_EPC_REG];
}

void cp0_load_linked(struct r4300_core* r4300, uint32_t address)
{
    uint32_t physical;

    if ((address & UINT32_C(0xc0000000)) == UINT32_C(0x80000000)) {
        physical = address & UINT32_C(0x1fffffff);
    }
    else {
        physical = (r4300->cp0.tlb.LUT_r[address >> 12] & UINT32_C(0xfffff000))
                 | (address & UINT32_C(0xfff));
        /* outside Aleck64 the LUT marks valid entries with bit 31 */
        if (!g_aleck64_enabled)
            physical &= UINT32_C(0x1fffffff);
    }

    r4300_cp0_regs(&r4300->cp0)[CP0_LLADDR_REG] = physical >> 4;
    r4300->llbit = 1;
}
