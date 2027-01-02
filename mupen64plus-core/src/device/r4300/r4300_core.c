/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - r4300_core.c                                            *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2014 Bobby Smiles                                       *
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

#include "r4300_core.h"
#include "cached_interp.h"
#if defined(COUNT_INSTR)
#include "instr_counters.h"
#endif
#include "new_dynarec/new_dynarec.h"
#include "pure_interp.h"
#include "recomp.h"

#include "api/callbacks.h"
#include "api/debugger.h"
#include "api/m64p_types.h"
#ifdef DBG
#include "debugger/dbg_debugger.h"
#include "device/aleck64/aleck64.h"
#endif
#include "main/main.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

void init_r4300(struct r4300_core* r4300, struct memory* mem, struct mi_controller* mi, struct rdram* rdram, const struct interrupt_handler* interrupt_handlers,
    unsigned int emumode, unsigned int count_per_op, unsigned int count_per_op_denom_pot, int no_compiled_jump, int randomize_interrupt, uint32_t start_address)
{
    /* Both dynarec layouts coexist; always pass the real hot-state pointer (the
     * cpN accessors gate its use on the selected backend) and always initialise
     * the Hacktarux recomp fields. */
    struct new_dynarec_hot_state* new_dynarec_hot_state =
        &r4300->new_dynarec_hot_state;

    r4300->emumode = emumode;
    init_cp0(&r4300->cp0, count_per_op, count_per_op_denom_pot, new_dynarec_hot_state, interrupt_handlers);
    init_cp1(&r4300->cp1, new_dynarec_hot_state);
    init_cp2(&r4300->cp2, new_dynarec_hot_state);

    r4300->recomp.no_compiled_jump = no_compiled_jump;

    r4300->mem = mem;
    r4300->mi = mi;
    r4300->rdram = rdram;
    r4300->randomize_interrupt = randomize_interrupt;
    r4300->start_address = start_address;
    srand((unsigned int) time(NULL));
}

void poweron_r4300(struct r4300_core* r4300)
{
    /* clear registers */
    memset(r4300_regs(r4300), 0, 32*sizeof(int64_t));
    *r4300_mult_hi(r4300) = 0;
    *r4300_mult_lo(r4300) = 0;
    r4300->llbit = 0;

    *r4300_pc_struct(r4300) = NULL;
    r4300->delay_slot = 0;
    r4300->skip_jump = 0;
    r4300->reset_hard_job = 0;


    /* recomp init (Hacktarux dynarec state; always present) */
    r4300->recomp.delay_slot_compiled = 0;
    r4300->recomp.fast_memory = 1;
    r4300->recomp.local_rs = 0;
    r4300->recomp.dyna_interp = 0;
    r4300->recomp.jumps_table = NULL;
    r4300->recomp.jumps_number = 0;
    r4300->recomp.max_jumps_number = 0;
    r4300->recomp.jump_start8 = 0;
    r4300->recomp.jump_start32 = 0;
#if defined(__x86_64__)
    r4300->recomp.riprel_table = NULL;
    r4300->recomp.riprel_number = 0;
    r4300->recomp.max_riprel_number = 0;
#endif

#if defined(__x86_64__)
    r4300->recomp.save_rsp = 0;
    r4300->recomp.save_rip = 0;
#else
    r4300->recomp.save_ebp = 0;
    r4300->recomp.save_ebx = 0;
    r4300->recomp.save_esi = 0;
    r4300->recomp.save_edi = 0;
    r4300->recomp.save_esp = 0;
    r4300->recomp.save_eip = 0;
#endif

    r4300->recomp.branch_taken = 0;
    r4300->recomp.dyna_setup_started = 0;

    /* setup CP0 registers */
    poweron_cp0(&r4300->cp0);

    /* setup CP1 registers */
    poweron_cp1(&r4300->cp1);

    /* setup CP2 registers */
    poweron_cp2(&r4300->cp2);
}


extern int frame_break;
static void run_r4300_slice(struct r4300_core* r4300)
{
    *r4300_stop(r4300) = 0;

    /* clear instruction counters */
#if defined(COUNT_INSTR)
    memset(instr_count, 0, 131*sizeof(instr_count[0]));
#endif

    if (r4300->emumode == EMUMODE_PURE_INTERPRETER)
    {
        DebugMessage(M64MSG_INFO, "Starting R4300 emulator: Pure Interpreter");
        r4300->emumode = EMUMODE_PURE_INTERPRETER;
        run_pure_interpreter(r4300);
    }
#if defined(DYNAREC)
    else if (r4300->emumode >= 2)
    {
        /* Re-enterable per-frame (fork has no libco): initialise the selected
         * dynarec once, then each slice re-enters it (resuming at the seeded
         * pcaddr / recompiled address). The start call returns on frame_break
         * (yield) or on a real stop; only tear down on a real stop. */
        static int l_dyna_inited = 0;
#ifdef HAVE_DYNAREC_HACKTARUX
        int hacktarux = (r4300_jit_backend == R4300_JIT_HACKTARUX);
#else
        int hacktarux = 0;
#endif

        if (!l_dyna_inited)
        {
            DebugMessage(M64MSG_INFO, "Starting R4300 emulator: Dynamic Recompiler (%s)",
                hacktarux ? "Hacktarux" : "Ari64");
            r4300->emumode = EMUMODE_DYNAREC;
            init_blocks(&r4300->cached_interp);

            if (!hacktarux)
            {
#ifdef NEW_DYNAREC
                new_dynarec_init();
#endif
            }
#ifdef HAVE_DYNAREC_HACKTARUX
            else
            {
                r4300->cached_interp.fin_block = dynarec_fin_block;
                r4300->cached_interp.not_compiled = dynarec_notcompiled;
                r4300->cached_interp.not_compiled2 = dynarec_notcompiled2;
                r4300->cached_interp.init_block = dynarec_init_block;
                r4300->cached_interp.free_block = dynarec_free_block;
                r4300->cached_interp.recompile_block = dynarec_recompile_block;
            }
#endif
            l_dyna_inited = 1;
        }

        if (!hacktarux)
        {
#ifdef NEW_DYNAREC
            new_dyna_start();
#endif
        }
#ifdef HAVE_DYNAREC_HACKTARUX
        else
        {
            dyna_start(dynarec_setup_code);
            /* The trailing pc++ is end-of-run cleanup from the original
             * run-to-completion model; under the per-frame yield it would
             * corrupt the PC the next slice resumes from, so only advance on a
             * genuine stop. */
            if (!frame_break)
                (*r4300_pc_struct(r4300))++;
#if defined(PROFILE_R4300)
            profile_write_end_of_code_blocks(r4300);
#endif
        }
#endif

        if (!frame_break)
        {
#ifdef NEW_DYNAREC
            if (!hacktarux)
                new_dynarec_cleanup();
#endif
            free_blocks(&r4300->cached_interp);
#ifdef HAVE_DYNAREC_HACKTARUX
            dyna_jump_out_free();
#endif
            r4300->recomp.dyna_setup_started = 0; /* next ROM boots from start_address */
            l_dyna_inited = 0; /* allow re-init for the next ROM */
        }
    }
#endif
    else /* if (r4300->emumode == EMUMODE_INTERPRETER) */
    {
        /* Re-enterable per-frame (fork has no libco): set up the cached
         * interpreter and jump to the boot address once; on subsequent slices
         * run_cached_interpreter resumes from the current PC. The loop breaks
         * when retro_return sets the stop flag (frame_break yield); only tear
         * the block cache down on a real stop, never on a per-frame yield. */
        static int l_cached_inited = 0;
        if (!l_cached_inited)
        {
            DebugMessage(M64MSG_INFO, "Starting R4300 emulator: Cached Interpreter");
            r4300->emumode = EMUMODE_INTERPRETER;
            r4300->cached_interp.fin_block = cached_interp_FIN_BLOCK;
            r4300->cached_interp.not_compiled = cached_interp_NOTCOMPILED;
            r4300->cached_interp.not_compiled2 = cached_interp_NOTCOMPILED2;
            r4300->cached_interp.init_block = cached_interp_init_block;
            r4300->cached_interp.free_block = cached_interp_free_block;
            r4300->cached_interp.recompile_block = cached_interp_recompile_block;

            init_blocks(&r4300->cached_interp);
            cached_interpreter_jump_to(r4300, r4300->start_address);

            /* Prevent segfault on failed cached_interpreter_jump_to */
            if (!r4300->cached_interp.actual->block) {
                return;
            }

            r4300->cp0.last_addr = *r4300_pc(r4300);
            l_cached_inited = 1;
        }

        run_cached_interpreter(r4300);

        if (!frame_break)
        {
            free_blocks(&r4300->cached_interp);
            l_cached_inited = 0; /* allow re-init for the next ROM */
        }
    }

    if (frame_break)
        return; /* per-frame yield: skip teardown, resume on next slice */

    DebugMessage(M64MSG_INFO, "R4300 emulator finished.");

    /* print instruction counts */
#if defined(COUNT_INSTR)
    if (r4300->emumode == EMUMODE_DYNAREC)
        instr_counters_print();
#endif
}

void run_r4300(struct r4300_core* r4300)
{
#ifdef OSAL_SSE
    /* The frontend's MXCSR is not the game's, which has its own rounding mode and
     * flushes results too small. Code of the Hacktarux JIT goes by it; the others
     * set what they need. */
    const unsigned int host = _mm_getcsr();
    unsigned int game = 0x9f80;
#ifdef HAVE_DYNAREC_HACKTARUX
    if (r4300->emumode >= 2 && r4300_jit_backend == R4300_JIT_HACKTARUX)
        game = r4300->cp1.mxcsr;
#endif
    _mm_setcsr(game);
#endif

    run_r4300_slice(r4300);

#ifdef OSAL_SSE
    _mm_setcsr(host);
#endif
}

/* ari64 keeps the live CPU registers/hi/lo/stop/pc inside new_dynarec_hot_state
 * (its generated code addresses them there); the interpreters and the Hacktarux
 * dynarec use the base struct fields. These accessors return whichever the
 * currently active core uses. The backend is fixed for a session (selected at
 * load time), so this is a cheap branch, not a hot-path hazard. */
static int r4300_uses_ari64_hot_state(struct r4300_core* r4300)
{
    return (r4300->emumode == EMUMODE_DYNAREC)
        && (r4300_jit_backend == R4300_JIT_ARI64);
}

int64_t* r4300_regs(struct r4300_core* r4300)
{
    return r4300_uses_ari64_hot_state(r4300)
        ? r4300->new_dynarec_hot_state.regs
        : r4300->regs;
}

int64_t* r4300_mult_hi(struct r4300_core* r4300)
{
    return r4300_uses_ari64_hot_state(r4300)
        ? &r4300->new_dynarec_hot_state.hi
        : &r4300->hi;
}

int64_t* r4300_mult_lo(struct r4300_core* r4300)
{
    return r4300_uses_ari64_hot_state(r4300)
        ? &r4300->new_dynarec_hot_state.lo
        : &r4300->lo;
}

unsigned int* r4300_llbit(struct r4300_core* r4300)
{
    return &r4300->llbit;
}

uint32_t* r4300_pc(struct r4300_core* r4300)
{
    return r4300_uses_ari64_hot_state(r4300)
        ? (uint32_t*)&r4300->new_dynarec_hot_state.pcaddr
        : &(*r4300_pc_struct(r4300))->addr;
}

struct precomp_instr** r4300_pc_struct(struct r4300_core* r4300)
{
    return r4300_uses_ari64_hot_state(r4300)
        ? &r4300->new_dynarec_hot_state.pc
        : &r4300->pc;
}

int* r4300_stop(struct r4300_core* r4300)
{
    return r4300_uses_ari64_hot_state(r4300)
        ? &r4300->new_dynarec_hot_state.stop
        : &r4300->stop;
}

unsigned int get_r4300_emumode(struct r4300_core* r4300)
{
    return r4300->emumode;
}

/* What is fetched where nothing answers: loops of nothing. A game that has
 * gone astray ends up there, and would go on through one empty page after
 * the other with no branch to count its time at, so that no frame ended and
 * every page was compiled. In a loop it waits for an interrupt, as good as
 * the console does. As long as the longest run a recompiler reads from the
 * start of a page. */
#define NOTHING_WORDS (1024 + 1024 / 4 + 8)

uint32_t *fetch_of_nothing(uint32_t address)
{
    static uint32_t words[NOTHING_WORDS];
    if (words[0] == 0)
    {
        unsigned i;
        for (i = 0; i < NOTHING_WORDS; i += 2)
            words[i] = UINT32_C(0x1000ffff); /* B to itself, a NOP after it */
    }
    return &words[(address & UINT32_C(0xfff)) >> 2];
}

/* Whether no memory is at physical @address: past the RDRAM up to the RSP's,
 * the RCP's registers, and past the cartridge up to the PIF */
int nothing_to_fetch(struct r4300_core* r4300, uint32_t address)
{
    if (address < RDRAM_MAX_SIZE)
        return 0;
    if (address < MM_RSP_MEM)
        return 1;
    if (address < MM_DOM2_ADDR1)
        return address >= MM_RSP_REGS;
    return address >= MM_CART_ROM && address < MM_PIF_MEM && !g_aleck64_enabled
        && address - MM_CART_ROM >= g_dev.cart.cart_rom.rom_size;
}

/* A block ran into the next at @address: where the first page of RDRAM is
 * from there on that has more than zeros, which do nothing but pass (their
 * time is counted by the address). No page of them is compiled, a game
 * gone astray would have most of the RDRAM's. */
uint32_t past_empty_pages(struct r4300_core* r4300, uint32_t address)
{
    while ((address & UINT32_C(0xc0000000)) == UINT32_C(0x80000000)
            && (address & UINT32_C(0x1fffffff)) < r4300->rdram->dram_size)
    {
        const uint32_t *mem = mem_base_u32(r4300->mem->base, address & UINT32_C(0x1ffffffc));
        const uint32_t end  = (address & UINT32_C(0xfffff000)) + UINT32_C(0x1000);
        uint32_t left;
        for (left = (end - address) >> 2; left && *mem == 0; left--)
            mem++;
        if (left)
            break;
        address = end;
    }
    return address;
}

uint32_t *fast_mem_access(struct r4300_core* r4300, uint32_t address)
{
    uint32_t *mem;

    /* This code is performance critical, specially on pure interpreter mode.
     * Removing error checking saves some time, but the emulator may crash. */

    if ((address & UINT32_C(0xc0000000)) != UINT32_C(0x80000000)) {
        address = virtual_to_physical_address(r4300, address, 2);
        if (address == 0) // TLB exception
            return NULL;

        /* Aleck64 games run code from the arcade board SDRAM, which answers
         * the whole 0x80000000-0xc07fffff physical range (TLB results are
         * true physicals in aleck64 mode, see tlb_map) */
        if (g_aleck64_enabled && address >= UINT32_C(0x80000000)
            && address <= UINT32_C(0xc07fffff))
            return aleck64_fast_mem(address);
    }

    address &= UINT32_C(0x1ffffffc);

    if (address >= RDRAM_MAX_SIZE && nothing_to_fetch(r4300, address))
        return fetch_of_nothing(address);

    /* (NULL where the memory is held compressed and has no place for it) */
    mem = mem_base_u32(r4300->mem->base, address);
    return mem ? mem : fetch_of_nothing(address);
}

/* Read aligned word from memory.
 * address may not be word-aligned for byte or hword accesses.
 * Alignment is taken care of when calling mem handler.
 */
int r4300_read_aligned_word(struct r4300_core* r4300, uint32_t address, uint32_t* value)
{
    if ((address & UINT32_C(0xc0000000)) != UINT32_C(0x80000000)) {
        address = virtual_to_physical_address(r4300, address, 0);
        if (address == 0) {
            return 0;
        }

        /* Aleck64: the arcade bus answers physicals >= 0x80000000 unmasked */
        if (g_aleck64_enabled && address >= UINT32_C(0x80000000)) {
            mem_read32(mem_get_handler(r4300->mem, address), address & ~UINT32_C(3), value);
            return 1;
        }
    }

    address &= UINT32_C(0x1ffffffc);

    mem_read32(mem_get_handler(r4300->mem, address), address & ~UINT32_C(3), value);

    return 1;
}

/* Read aligned dword from memory. That address may not be a multiple of eight
 * for LDL and LDR (nor for SDL and SDR below): BadVAddr is to have all of it. */
int r4300_read_aligned_dword(struct r4300_core* r4300, uint32_t address, uint64_t* value)
{
    uint32_t w[2];

    if ((address & UINT32_C(0xc0000000)) != UINT32_C(0x80000000)) {
        address = virtual_to_physical_address(r4300, address, 0);
        if (address == 0) {
            return 0;
        }

        /* Aleck64: the arcade bus answers physicals >= 0x80000000 unmasked */
        if (g_aleck64_enabled && address >= UINT32_C(0x80000000)) {
            const struct mem_handler* h = mem_get_handler(r4300->mem, address);
            address &= ~UINT32_C(7);
            mem_read32(h, address + 0, &w[0]);
            mem_read32(h, address + 4, &w[1]);
            *value = ((uint64_t)w[0] << 32) | w[1];
            return 1;
        }
    }

    address &= UINT32_C(0x1ffffff8);

    const struct mem_handler* handler = mem_get_handler(r4300->mem, address);
    mem_read32(handler, address + 0, &w[0]);
    mem_read32(handler, address + 4, &w[1]);

    *value = ((uint64_t)w[0] << 32) | w[1];

    return 1;
}

/* Write aligned word to memory.
 * address may not be word-aligned for byte or hword accesses.
 * Alignment is taken care of when calling mem handler.
 */
int r4300_write_aligned_word(struct r4300_core* r4300, uint32_t address, uint32_t value, uint32_t mask)
{
    if ((address & UINT32_C(0xc0000000)) != UINT32_C(0x80000000)) {

        invalidate_r4300_cached_code(r4300, address, 4);

        address = virtual_to_physical_address(r4300, address, 1);
        if (address == 0) {
            return 0;
        }

        /* Aleck64: the arcade bus answers physicals >= 0x80000000 unmasked */
        if (g_aleck64_enabled && address >= UINT32_C(0x80000000)) {
            invalidate_r4300_cached_code(r4300, address, 4);
            mem_write32(mem_get_handler(r4300->mem, address), address & ~UINT32_C(3), value, mask);
            return 1;
        }
    }

    invalidate_r4300_cached_code(r4300, address, 4);
    invalidate_r4300_cached_code(r4300, address ^ UINT32_C(0x20000000), 4);

    address &= UINT32_C(0x1ffffffc);

    mem_write32(mem_get_handler(r4300->mem, address), address & ~UINT32_C(3), value, mask);

    return 1;
}

/* Write aligned dword to memory */
int r4300_write_aligned_dword(struct r4300_core* r4300, uint32_t address, uint64_t value, uint64_t mask)
{
    if ((address & UINT32_C(0xc0000000)) != UINT32_C(0x80000000)) {

        invalidate_r4300_cached_code(r4300, address & ~UINT32_C(7), 8);

        address = virtual_to_physical_address(r4300, address, 1);
        if (address == 0) {
            return 0;
        }

        /* Aleck64: the arcade bus answers physicals >= 0x80000000 unmasked */
        if (g_aleck64_enabled && address >= UINT32_C(0x80000000)) {
            const struct mem_handler* h = mem_get_handler(r4300->mem, address);
            address &= ~UINT32_C(7);
            invalidate_r4300_cached_code(r4300, address, 8);
            mem_write32(h, address + 0, value >> 32,      mask >> 32);
            mem_write32(h, address + 4, (uint32_t) value, (uint32_t) mask      );
            return 1;
        }
    }

    address &= ~UINT32_C(7);
    invalidate_r4300_cached_code(r4300, address, 8);
    invalidate_r4300_cached_code(r4300, address ^ UINT32_C(0x20000000), 8);

    address &= UINT32_C(0x1ffffff8);

    const struct mem_handler* handler = mem_get_handler(r4300->mem, address);
    mem_write32(handler, address + 0, value >> 32,      mask >> 32);
    /* past RDRAM there are only the RCP and its busses, which take one word */
    if (address < UINT32_C(0x04000000) || mask != ~UINT64_C(0))
        mem_write32(handler, address + 4, (uint32_t) value, (uint32_t) mask      );

    return 1;
}

void invalidate_r4300_cached_code(struct r4300_core* r4300, uint32_t address, size_t size)
{
    if (r4300->emumode != EMUMODE_PURE_INTERPRETER)
    {
#ifdef NEW_DYNAREC
        if (r4300->emumode == EMUMODE_DYNAREC && r4300_jit_backend == R4300_JIT_ARI64)
        {
            invalidate_cached_code_new_dynarec(r4300, address, size);
        }
        else
#endif
        {
            invalidate_cached_code_hacktarux(r4300, address, size);
        }
    }
}


void generic_jump_to(struct r4300_core* r4300, uint32_t address)
{
    switch(r4300->emumode)
    {
    case EMUMODE_PURE_INTERPRETER:
        if (address & 3)
            unaligned_fetch_exception(r4300, address);
        else
            *r4300_pc(r4300) = address;
        break;

    case EMUMODE_INTERPRETER:
        cached_interpreter_jump_to(r4300, address);
        break;

    case EMUMODE_DYNAREC:
        /* NO_ASM means "no Hacktarux x86 assembly dynarec". It must not compile
         * out the ari64 path, which is plain C plus its own linkage: gating the
         * whole case on it made every -DNO_ASM build (i.e. every ARM/aarch64
         * board) fall through to default and do nothing here. exception_general
         * then set EPC/Cause/EXL but never moved the PC to 0x80000180, so the
         * guest's exception handler never ran, EXL stayed latched, and the game
         * deadlocked in libultra's idle thread waiting for an interrupt that
         * could no longer be delivered. Mirror the narrower guards already used
         * in interrupt.c and cp0.c. */
#ifdef NEW_DYNAREC
        if (r4300_jit_backend == R4300_JIT_ARI64)
        {
            r4300->new_dynarec_hot_state.pcaddr = address;
            r4300->new_dynarec_hot_state.pending_exception = 1;
            break;
        }
#endif
#if !defined(NO_ASM) && defined(HAVE_DYNAREC_HACKTARUX)
        dynarec_jump_to(r4300, address);
        /* A jump the interpreter runs goes on in generated code from here,
         * past what would clear this. An exception in a delay slot has
         * exception_epilog to do it. */
        if (!r4300->delay_slot)
            r4300->recomp.dyna_interp = 0;
#endif
        break;

    default:
        /* should not happen */
        break;
    }
}


/* The loader has invalidated the code the state made stale first. */
void savestates_load_set_pc(struct r4300_core* r4300, uint32_t pc)
{
    generic_jump_to(r4300, pc);
}
