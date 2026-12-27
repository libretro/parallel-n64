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
#include "device/memory/m64p_memory.h"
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

unsigned int cp0_nested_exceptions;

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
    memset(cp0->regs_high, 0, sizeof(cp0->regs_high));
    cp0_extend_wide_registers(cp0);

    /* XXX: clarify what is done on poweron, in soft_reset and in execute... */
    cp0->interrupt_unsafe_state = 0;
    cp0_nested_exceptions = 0;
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


uint64_t cp0_read_wide(struct cp0* cp0, unsigned int reg)
{
    return ((uint64_t)cp0->regs_high[reg] << 32) | r4300_cp0_regs(cp0)[reg];
}

void cp0_write_wide(struct cp0* cp0, unsigned int reg, uint64_t value)
{
    r4300_cp0_regs(cp0)[reg] = (uint32_t)value;
    cp0->regs_high[reg]      = (uint32_t)(value >> 32);
}

void cp0_extend_wide_registers(struct cp0* cp0)
{
    static const unsigned char wide[] = { CP0_CONTEXT_REG, CP0_BADVADDR_REG, CP0_EPC_REG, CP0_ERROREPC_REG };
    const uint32_t* cp0_regs = r4300_cp0_regs(cp0);
    size_t i;

    for (i = 0; i < sizeof(wide); i++)
        cp0->regs_high[wide[i]] = (uint32_t)((int32_t)cp0_regs[wide[i]] >> 31);
    /* (both bits of the region are as the address's sign) */
    cp0->regs_high[CP0_XCONTEXT_REG] = cp0_regs[CP0_XCONTEXT_REG] >> 31;
    cp0->regs_high[CP0_ENTRYHI_REG]  = (cp0_regs[CP0_ENTRYHI_REG] >> 31) ? UINT32_C(0xC00000FF) : 0;
}

void cp0_bad_address(struct cp0* cp0, uint64_t address)
{
    uint32_t* cp0_regs = r4300_cp0_regs(cp0);
    /* the region and the page pair */
    const uint64_t vpn = ((address >> 62) << 31) | (((address >> 13) & UINT64_C(0x7FFFFFF)) << 4);

    cp0_write_wide(cp0, CP0_BADVADDR_REG, address);
    cp0_regs[CP0_CONTEXT_REG] = (cp0_regs[CP0_CONTEXT_REG] & UINT32_C(0xFF80000F))
        | ((uint32_t)vpn & UINT32_C(0x007FFFF0));
    cp0_write_wide(cp0, CP0_XCONTEXT_REG,
        (cp0_read_wide(cp0, CP0_XCONTEXT_REG) & ~UINT64_C(0x1FFFFFFFF)) | vpn);
}

/* and EntryHi: the address space it was in stays */
static void cp0_bad_page(struct cp0* cp0, uint64_t address)
{
    cp0_bad_address(cp0, address);
    cp0_write_wide(cp0, CP0_ENTRYHI_REG, (address & UINT64_C(0xC00000FFFFFFE000))
        | (r4300_cp0_regs(cp0)[CP0_ENTRYHI_REG] & UINT32_C(0xFF)));
}

/* The CPU was sent to an address that is not of a word: the error is that of
 * fetching there, after the jump and its delay slot. */
void unaligned_fetch_exception(struct r4300_core* r4300, uint32_t address)
{
    uint32_t* cp0_regs = r4300_cp0_regs(&r4300->cp0);

    cp0_bad_page(&r4300->cp0, (uint64_t)(int64_t)(int32_t)address);
    cp0_regs[CP0_CAUSE_REG] = (cp0_regs[CP0_CAUSE_REG] & ~UINT32_C(0x3000007c))
        | CP0_CAUSE_EXCCODE_ADEL;
    if (!(cp0_regs[CP0_STATUS_REG] & CP0_STATUS_EXL))
    {
        cp0_write_wide(&r4300->cp0, CP0_EPC_REG, (uint64_t)(int64_t)(int32_t)address);
        cp0_regs[CP0_CAUSE_REG] &= ~CP0_CAUSE_BD;
    }
    cp0_regs[CP0_STATUS_REG] |= CP0_STATUS_EXL;

    generic_jump_to(r4300, (cp0_regs[CP0_STATUS_REG] & CP0_STATUS_BEV)
        ? UINT32_C(0xbfc00380) : UINT32_C(0x80000180));
    r4300->cp0.last_addr = *r4300_pc(r4300);
    exception_epilog(r4300);
}

int cp0_addresses_64_bits(uint32_t status)
{
    if ((status & (CP0_STATUS_EXL | CP0_STATUS_ERL)) || !(status & UINT32_C(0x18)))
        return (status & UINT32_C(0x80)) != 0;
    return (status & ((status & UINT32_C(0x10)) ? UINT32_C(0x20) : UINT32_C(0x40))) != 0;
}

/* Whether an entry is of the page at an address, valid or not */
static int tlb_entry_matches(const struct tlb_entry* e, uint64_t address, uint32_t asid)
{
    const uint32_t vpn2 = (uint32_t)(address >> 13) & UINT32_C(0x7FFFFFF);

    return ((vpn2 ^ e->vpn2) & ~(uint32_t)e->mask) == 0
        && (unsigned int)(address >> 62) == (unsigned char)e->r
        && (e->g || e->asid == asid);
}

/* Where an exception taken inside a handler goes: to the general vector. A
 * handler that is itself nothing but one takes them for ever, with no branch
 * to count its time at, and no frame would end. More of them than fit in one,
 * and it waits where nothing is (fetch_of_nothing) for a reset, which is all
 * that gets a console out of it too. */
static uint32_t nested_vector(struct r4300_core* r4300, uint32_t vector)
{
    if (++cp0_nested_exceptions < 0x4000)
        return vector;
    cp0_nested_exceptions = 0;
    return UINT32_C(0x80000000) + RDRAM_MAX_SIZE;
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

    cp0_bad_page(&r4300->cp0, (uint64_t)(int64_t)(int32_t)address);

    /* A miss taken inside a handler (EXL already set) goes to the general
     * vector and leaves EPC and BD alone, so the handler's own ERET still
     * returns where the first exception was taken. */
    exl = (status & CP0_STATUS_EXL) != 0;
    if (exl)
    {
        generic_jump_to(r4300, nested_vector(r4300, UINT32_C(0x80000180)));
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

        /* an entry for the page that is not valid, or not dirty */
        for (i = 0; i < 32; i++)
        {
            if (tlb_entry_matches(&r4300->cp0.tlb.entries[i], (uint64_t)(int64_t)(int32_t)address,
                    cp0_regs[CP0_ENTRYHI_REG] & UINT32_C(0xff))) {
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
        r4300->cp0.regs_high[CP0_EPC_REG] = (uint32_t)((int32_t)cp0_regs[CP0_EPC_REG] >> 31);
    }

    r4300->cp0.last_addr = *r4300_pc(r4300);

    exception_epilog(r4300);
}

/* @vector: that of a refill, if it is one and no handler is running; or 0x180 */
static void exception_at(struct r4300_core* r4300, uint32_t vector)
{
    uint32_t* cp0_regs = r4300_cp0_regs(&r4300->cp0);
    const int nested   = (cp0_regs[CP0_STATUS_REG] & CP0_STATUS_EXL) != 0;

    cp0_update_count(r4300);

    /* An exception taken inside a handler (EXL already set) keeps the
     * handler's EPC and BD, so its own ERET still returns where the first
     * exception was taken. */
    if (!nested)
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
        r4300->cp0.regs_high[CP0_EPC_REG] = (uint32_t)((int32_t)cp0_regs[CP0_EPC_REG] >> 31);
    }
    else
    {
        vector = 0x180;
    }
    cp0_regs[CP0_STATUS_REG] |= CP0_STATUS_EXL;

    /* BEV selects the bootstrap vectors in the PIF ROM */
    vector += (cp0_regs[CP0_STATUS_REG] & CP0_STATUS_BEV)
        ? UINT32_C(0xbfc00200) : UINT32_C(0x80000000);
    generic_jump_to(r4300, nested ? nested_vector(r4300, vector) : vector);

    r4300->cp0.last_addr = *r4300_pc(r4300);

    exception_epilog(r4300);
}

void exception_general(struct r4300_core* r4300)
{
    exception_at(r4300, 0x180);
}

/* (what cp0_resolve_address then returns) */
static int address_exception(struct r4300_core* r4300, uint32_t code, uint32_t vector)
{
    uint32_t* cp0_regs = r4300_cp0_regs(&r4300->cp0);

    cp0_regs[CP0_CAUSE_REG] = (cp0_regs[CP0_CAUSE_REG] & ~UINT32_C(0x3000007c)) | code;
    exception_at(r4300, vector);
    return -1;
}

int64_t cp0_address_error(struct r4300_core* r4300, uint64_t address, int store)
{
    cp0_bad_page(&r4300->cp0, address);
    return address_exception(r4300, store ? CP0_CAUSE_EXCCODE_ADES : CP0_CAUSE_EXCCODE_ADEL, 0x180);
}

/* Whether the mode the CPU is in has a segment at a 64-bit address */
static int cp0_in_a_segment(uint32_t status, uint64_t address)
{
    const unsigned int region = (unsigned int)(address >> 62);
    const uint64_t offset     = address & UINT64_C(0x3FFFFFFFFFFFFFFF);

    if (!(status & (CP0_STATUS_EXL | CP0_STATUS_ERL)) && (status & CP0_STATUS_MODE_MASK)
            && region > ((status & CP0_STATUS_MODE_U) ? 0u : 1u))
        return 0;
    if (region == 2)
        return (offset & UINT64_C(0x07FFFFFF00000000)) == 0;
    return offset < ((region == 3) ? UINT64_C(0xFF80000000) : UINT64_C(0x10000000000));
}

/* Memory at a physical address, for a virtual one that the LUTs do not go by:
 * the one KSEG1 has it at, or where nothing is */
static uint32_t cp0_uncached(uint32_t physical)
{
    return (physical < UINT32_C(0x20000000))
        ? UINT32_C(0xa0000000) | physical
        : UINT32_C(0xa4900000) | (physical & UINT32_C(0xffff));
}

int64_t cp0_resolve_address(struct r4300_core* r4300, uint64_t address,
        uint32_t align_mask, int store)
{
    const uint32_t status = r4300_cp0_regs(&r4300->cp0)[CP0_STATUS_REG];
    /* the recompilers' own loads and stores take a 32-bit address, and what
     * they leave to the interpreter is to go where those do */
    const int compiled = r4300->emumode == EMUMODE_DYNAREC;
    const uint32_t asid = r4300_cp0_regs(&r4300->cp0)[CP0_ENTRYHI_REG] & UINT32_C(0xff);
    uint32_t code;
    size_t i;

    if ((address & align_mask) != 0
        || (!compiled && address != (uint64_t)(int64_t)(int32_t)address
            && ((!cp0_addresses_64_bits(status) && (address >> 62) != 2) || !cp0_in_a_segment(status, address))))
    {
        return cp0_address_error(r4300, address, store);
    }

    /* XKPHYS: bits 31:0 are the physical address outright. 64-bit-clean code
     * reaches for it to touch hardware without a TLB entry - the open homebrew
     * IPL3 and the games built on it read the cartridge that way. It is let
     * through without KX, too. */
    if ((address >> 62) == 2)
    {
        return compiled
            ? (((address >> 59) & 7) == 3 ? UINT32_C(0x80000000) : UINT32_C(0xa0000000)) | (uint32_t)address
            : cp0_uncached((uint32_t)address);
    }

    if (compiled || address == (uint64_t)(int64_t)(int32_t)address)
        return (uint32_t)address;

    for (i = 0; i < 32; i++)
    {
        const struct tlb_entry* e = &r4300->cp0.tlb.entries[i];
        const uint32_t size = ((uint32_t)e->mask << 12) | UINT32_C(0xfff); /* of a page, less one */
        const int odd       = (address & ((uint64_t)size + 1)) != 0;

        if (!tlb_entry_matches(e, address, asid))
            continue;

        if (!(odd ? e->v_odd : e->v_even))
            code = store ? CP0_CAUSE_EXCCODE_TLBS : CP0_CAUSE_EXCCODE_TLBL;
        else if (store && !(odd ? e->d_odd : e->d_even))
            code = CP0_CAUSE_EXCCODE_MOD;
        else
            return cp0_uncached(((odd ? e->phys_odd : e->phys_even) & ~size) | ((uint32_t)address & size));
        cp0_bad_page(&r4300->cp0, address);
        return address_exception(r4300, code, 0x180);
    }

    cp0_bad_page(&r4300->cp0, address);
    return address_exception(r4300, store ? CP0_CAUSE_EXCCODE_TLBS : CP0_CAUSE_EXCCODE_TLBL, 0x80);
}

void cp0_compiled_address_error(struct r4300_core* r4300, uint32_t address, int store)
{
    if (r4300_jit_backend == R4300_JIT_ARI64)
        *r4300_pc(r4300) -= 4;
    else
        --*r4300_pc_struct(r4300);

    cp0_address_error(r4300, (uint64_t)(int64_t)(int32_t)address, store);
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
