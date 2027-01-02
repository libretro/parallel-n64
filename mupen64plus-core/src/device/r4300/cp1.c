/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - cp1.c                                                   *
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

#include "cp0.h"
#include "cp1.h"
#include "r4300_core.h"

#include "new_dynarec/new_dynarec.h"

#define FCR31_FS_BIT UINT32_C(0x1000000)

#ifdef MSB_FIRST
#define DOUBLE_HALF_XOR 1
#else
#define DOUBLE_HALF_XOR 0
#endif

void init_cp1(struct cp1* cp1, struct new_dynarec_hot_state* new_dynarec_hot_state)
{
    /* Always store the ari64 hot-state pointer; the dispatch helpers gate its
     * use on the selected backend. */
    cp1->new_dynarec_hot_state = new_dynarec_hot_state;
}

void poweron_cp1(struct cp1* cp1)
{
    memset(cp1->regs, 0, 32 * sizeof(cp1->regs[0]));
    *r4300_cp1_fcr0(cp1) = UINT32_C(0xA00);
    *r4300_cp1_fcr31(cp1) = 0;

    set_fpr_pointers(cp1, UINT32_C(0x34000000)); /* c0_status value at poweron */
    cp1->mxcsr = cp1_mxcsr(0);
}


/* ari64 keeps the live fcr0/fcr31 and FPR pointer tables in its hot state; the
 * interpreters and Hacktarux use the cp1 struct fields. Dispatch on the
 * selected backend. */
extern unsigned int r4300_emumode;
extern unsigned int r4300_jit_backend;

static int cp1_uses_ari64_hot_state(struct cp1* cp1)
{
    return (cp1->new_dynarec_hot_state != NULL)
        && (r4300_emumode == EMUMODE_DYNAREC)
        && (r4300_jit_backend == R4300_JIT_ARI64);
}

cp1_reg* r4300_cp1_regs(struct cp1* cp1)
{
    return cp1->regs;
}

float** r4300_cp1_regs_simple(struct cp1* cp1)
{
    return cp1_uses_ari64_hot_state(cp1)
        ? cp1->new_dynarec_hot_state->cp1_regs_simple
        : cp1->regs_simple;
}

double** r4300_cp1_regs_double(struct cp1* cp1)
{
    return cp1_uses_ari64_hot_state(cp1)
        ? cp1->new_dynarec_hot_state->cp1_regs_double
        : cp1->regs_double;
}

uint32_t* r4300_cp1_fcr0(struct cp1* cp1)
{
    return cp1_uses_ari64_hot_state(cp1)
        ? &cp1->new_dynarec_hot_state->cp1_fcr0
        : &cp1->fcr0;
}

uint32_t* r4300_cp1_fcr31(struct cp1* cp1)
{
    return cp1_uses_ari64_hot_state(cp1)
        ? &cp1->new_dynarec_hot_state->cp1_fcr31
        : &cp1->fcr31;
}

void set_fpr_pointers(struct cp1* cp1, uint32_t newStatus)
{
    int i;

    // update the FPR register pointers
    if ((newStatus & CP0_STATUS_FR) == 0)
    {
        for (i = 0; i < 32; i++)
        {
            (r4300_cp1_regs_simple(cp1))[i] = &cp1->regs[i & ~1].float32[(i & 1) ^ DOUBLE_HALF_XOR];
            (r4300_cp1_regs_double(cp1))[i] = &cp1->regs[i & ~1].float64;
        }
    }
    else
    {
        for (i = 0; i < 32; i++)
        {
            (r4300_cp1_regs_simple(cp1))[i] = &cp1->regs[i].float32[DOUBLE_HALF_XOR];
            (r4300_cp1_regs_double(cp1))[i] = &cp1->regs[i].float64;
        }
    }
}

uint32_t cp1_mxcsr(uint32_t fcr31)
{
    /* nearest, towards zero, up and down are 0 to 3 there, and 0, 3, 2 and 1 here */
    return UINT32_C(0x1f80) | ((0u - fcr31) & 3) << 13 | ((fcr31 & FCR31_FS_BIT) ? UINT32_C(0x8000) : 0);
}
