/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - rdp_core.c                                              *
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

#include "rdp_core.h"

#include <string.h>

#include "device/memory/m64p_memory.h"
#include "device/rcp/mi/mi_controller.h"
#include "device/rcp/rsp/rsp_core.h"
#include "device/r4300/r4300_core.h"
#include "device/r4300/cp0.h"
#include "plugin/plugin.h"

extern int g_rsp_task_consumes_dp;

#define DPC_ADDRESS_MASK UINT32_C(0x00fffff8)

/* The RDP clock counter free-runs on hardware and nothing here ever moved
 * it, so it read back a constant zero.  Anything sampling it - libdragon
 * prints it in its RSP crash dump, profilers difference it across a frame -
 * saw the same nothing every time.
 *
 * Derive it from the cpu count, which is the only clock this core keeps.
 * The RDP runs at 62.5MHz against the count register's 46.875MHz, so four
 * of these to every three of those; the ratio matters less than the
 * counter advancing at a plausible rate and never going backwards.  It is
 * 24 bits wide and DPC_CLR_CLOCK_CTR restarts it, which is what the base
 * is for. */
static uint32_t dpc_clock_now(struct rdp_core* dp)
{
    const uint32_t* cp0_regs = r4300_cp0_regs(&dp->mi->r4300->cp0);
    uint32_t elapsed, whole;

    cp0_update_count(dp->mi->r4300);

    /* fold whole 3-count steps into the offset so the base never falls
     * more than three counts behind and the count wrap cannot skew it */
    elapsed         = cp0_regs[CP0_COUNT_REG] - dp->clock_base;
    whole           = elapsed / 3u;
    dp->clock_base += whole * 3u;
    dp->clock_offset += whole * 4u;

    return (dp->clock_offset + ((elapsed - whole * 3u) * 4u) / 3u)
         & UINT32_C(0x00ffffff);
}

void rdp_sync_dpc_clock(struct rdp_core* dp)
{
    dp->dpc_regs[DPC_CLOCK_REG] = dpc_clock_now(dp);
}

void rdp_restore_dpc_clock(struct rdp_core* dp)
{
    const uint32_t* cp0_regs = r4300_cp0_regs(&dp->mi->r4300->cp0);
    uint32_t clock = dp->dpc_regs[DPC_CLOCK_REG] & UINT32_C(0x00ffffff);
    /* It counts in fours from zero, and the counts into the next four show
     * as 0, 1 and 2: 3 is only in states that lost them once */
    uint32_t into  = clock & 3;

    if (into == 3)
        into = 0;
    dp->clock_base   = cp0_regs[CP0_COUNT_REG] - into;
    dp->clock_offset = clock - into;
}

/* Runs what there is from CURRENT up to @end */
static void run_list(struct rdp_core* dp, uint32_t end)
{
    uint32_t* regs = dp->dpc_regs;

    regs[DPC_STATUS_REG] |= DPC_STATUS_START_GCLK | DPC_STATUS_PIPE_BUSY | DPC_STATUS_CBUF_READY;
    regs[DPC_END_REG] = end;
    if (regs[DPC_CURRENT_REG] < end)
    {
        dp->synced = 0;
        gfx.processRDPList();
        if (dp->synced)
            regs[DPC_STATUS_REG] &= ~(DPC_STATUS_START_GCLK | DPC_STATUS_PIPE_BUSY);
    }
    regs[DPC_CURRENT_REG] = end;
}

/* Runs the list in hand and the one waiting for it, if any */
static void run_lists(struct rdp_core* dp)
{
    uint32_t* regs = dp->dpc_regs;
    const uint32_t end = regs[DPC_END_REG];

    if (regs[DPC_STATUS_REG] & DPC_STATUS_END_VALID)
    {
        run_list(dp, dp->first_end);
        regs[DPC_CURRENT_REG] = regs[DPC_START_REG];
        regs[DPC_STATUS_REG] &= ~(DPC_STATUS_START_VALID | DPC_STATUS_END_VALID);
    }
    run_list(dp, end);
}

/* The same for the CPU, whose interrupt it is */
static void run_lists_from_cpu(struct rdp_core* dp)
{
    int synced;

    if (dp->dpc_regs[DPC_CURRENT_REG] >= dp->dpc_regs[DPC_END_REG]
        && !(dp->dpc_regs[DPC_STATUS_REG] & DPC_STATUS_END_VALID))
    {
        run_lists(dp);
        return;
    }

    /* the renderer's CheckInterrupts is not to defer what is raised here */
    unprotect_framebuffers(&dp->fb);
    synced = dp->mi->regs[MI_INTR_REG] & MI_INTR_DP;
    dp->mi->regs[MI_INTR_REG] &= ~MI_INTR_DP;
    g_rsp_task_consumes_dp = 1;
    run_lists(dp);
    g_rsp_task_consumes_dp = 0;
    protect_framebuffers(&dp->fb);
    synced |= dp->mi->regs[MI_INTR_REG] & MI_INTR_DP;
    if (synced)
        signal_rcp_interrupt(dp->mi, MI_INTR_DP);
}

/* START is taken once and then waits for END, which makes it CURRENT: at once,
 * or after the list in hand when there still is one. */
static void write_start(struct rdp_core* dp, uint32_t value)
{
    if (dp->dpc_regs[DPC_STATUS_REG] & DPC_STATUS_START_VALID)
        return;
    dp->dpc_regs[DPC_START_REG]   = value & DPC_ADDRESS_MASK;
    dp->dpc_regs[DPC_STATUS_REG] |= DPC_STATUS_START_VALID;
}

static void write_end(struct rdp_core* dp, uint32_t value)
{
    uint32_t* regs = dp->dpc_regs;

    if ((regs[DPC_STATUS_REG] & (DPC_STATUS_START_VALID | DPC_STATUS_END_VALID)) == DPC_STATUS_START_VALID)
    {
        if (regs[DPC_CURRENT_REG] < regs[DPC_END_REG])
        {
            dp->first_end = regs[DPC_END_REG];
            regs[DPC_STATUS_REG] |= DPC_STATUS_END_VALID;
        }
        else
        {
            regs[DPC_CURRENT_REG] = regs[DPC_START_REG];
            regs[DPC_STATUS_REG] &= ~DPC_STATUS_START_VALID;
        }
    }
    regs[DPC_END_REG] = value & DPC_ADDRESS_MASK;
}

static void update_dpc_status(struct rdp_core* dp, uint32_t w, int from_rsp)
{
    /* clear / set xbus_dmem_dma */
    if (w & DPC_CLR_XBUS_DMEM_DMA) dp->dpc_regs[DPC_STATUS_REG] &= ~DPC_STATUS_XBUS_DMEM_DMA;
    if (w & DPC_SET_XBUS_DMEM_DMA) dp->dpc_regs[DPC_STATUS_REG] |= DPC_STATUS_XBUS_DMEM_DMA;

    /* clear / set freeze */
    if (w & DPC_CLR_FREEZE)
    {
        dp->dpc_regs[DPC_STATUS_REG] &= ~DPC_STATUS_FREEZE;

        if (dp->do_on_unfreeze & DELAY_DP_INT)
            signal_rcp_interrupt(dp->mi, MI_INTR_DP);
        if (dp->do_on_unfreeze & DELAY_UPDATESCREEN)
            gfx.updateScreen();
        dp->do_on_unfreeze = 0;

        if (dp->dpc_regs[DPC_CURRENT_REG] < dp->dpc_regs[DPC_END_REG]
            || (dp->dpc_regs[DPC_STATUS_REG] & DPC_STATUS_END_VALID))
        {
            if (from_rsp)
                run_lists(dp);
            else
                run_lists_from_cpu(dp);
        }
    }
    if (w & DPC_SET_FREEZE) dp->dpc_regs[DPC_STATUS_REG] |= DPC_STATUS_FREEZE;

    /* clear / set flush */
    if (w & DPC_CLR_FLUSH) dp->dpc_regs[DPC_STATUS_REG] &= ~DPC_STATUS_FLUSH;
    if (w & DPC_SET_FLUSH) dp->dpc_regs[DPC_STATUS_REG] |= DPC_STATUS_FLUSH;

    /* clear clock counter */
    if (w & DPC_CLR_CLOCK_CTR)
    {
        const uint32_t* cp0_regs = r4300_cp0_regs(&dp->mi->r4300->cp0);

        cp0_update_count(dp->mi->r4300);
        dp->clock_base   = cp0_regs[CP0_COUNT_REG];
        dp->clock_offset = 0;
        dp->dpc_regs[DPC_CLOCK_REG] = 0;
    }
}


void init_rdp(struct rdp_core* dp,
              struct rsp_core* sp,
              struct mi_controller* mi,
              struct memory* mem,
              struct rdram* rdram,
              struct r4300_core* r4300)
{
    dp->sp = sp;
    dp->mi = mi;

    init_fb(&dp->fb, mem, rdram, r4300);
}

void poweron_rdp(struct rdp_core* dp)
{
    memset(dp->dpc_regs, 0, DPC_REGS_COUNT*sizeof(uint32_t));
    memset(dp->dps_regs, 0, DPS_REGS_COUNT*sizeof(uint32_t));
    dp->dpc_regs[DPC_STATUS_REG] |= DPC_STATUS_CBUF_READY;

    dp->first_end = 0;
    dp->synced = 0;
    dp->do_on_unfreeze = 0;

    poweron_fb(&dp->fb);
}


void read_dpc_regs(void* opaque, uint32_t address, uint32_t* value)
{
    struct rdp_core* dp = (struct rdp_core*)opaque;
    uint32_t reg = dpc_reg(address);

    if (reg >= DPC_REGS_COUNT) {
        *value = 0;
        return;
    }

    if (reg == DPC_CLOCK_REG)
        dp->dpc_regs[DPC_CLOCK_REG] = dpc_clock_now(dp);

    *value = dp->dpc_regs[reg];
}

void write_dpc_regs(void* opaque, uint32_t address, uint32_t value, uint32_t mask)
{
    struct rdp_core* dp = (struct rdp_core*)opaque;
    uint32_t reg = dpc_reg(address);

    if (reg >= DPC_REGS_COUNT)
        return;

    /* the others are read-only */
    switch(reg)
    {
    case DPC_START_REG:
        write_start(dp, value & mask);
        break;
    case DPC_END_REG:
        write_end(dp, value & mask);
        if (!(dp->dpc_regs[DPC_STATUS_REG] & DPC_STATUS_FREEZE))
            run_lists_from_cpu(dp);
        break;
    case DPC_STATUS_REG:
        update_dpc_status(dp, value & mask, 0);
        break;
    }
}

void rdp_write_from_rsp(struct rdp_core* dp, uint32_t reg, uint32_t value)
{
    switch(reg)
    {
    case DPC_START_REG:
        write_start(dp, value);
        break;
    case DPC_END_REG:
        write_end(dp, value);
        run_lists(dp);
        break;
    case DPC_STATUS_REG:
        update_dpc_status(dp, value, 1);
        break;
    }
}


/* The span buffer, as DPS_BUFTEST_ADDR / DPS_BUFTEST_DATA expose it once
 * DPS_TEST_MODE has bit 0 set. A buffer row is 72 bits - two 32-bit colour
 * columns and a coverage byte - and takes four word addresses, so the
 * third word of each four keeps its low byte and the fourth reads zero.
 * The address register is seven bits: writes past 128 words wrap and only
 * the last 128 survive. With test access off the data register reads zero
 * and ignores writes. (n64brew RDP/Interface; constants as in cen64.) */
#define DPS_SPAN_WORDS 128
static uint32_t dps_span_buf[DPS_SPAN_WORDS];

/* A renderer that models what a draw leaves in the span buffer registers
 * two hooks: arm() on any DPS register write, and take(), which lays the
 * last draw over the first 32 stored words and reports whether there was
 * one; the draw clears the rest of the buffer. */
static void (*dps_hook_arm)(void);
static int  (*dps_hook_take)(uint32_t words[32]);

void rdp_set_dps_hooks(void (*arm)(void), int (*take)(uint32_t words[32]))
{
    dps_hook_arm = arm;
    dps_hook_take = take;
}

static void dps_materialize(void)
{
    if (dps_hook_take && dps_hook_take(dps_span_buf))
        memset(dps_span_buf + 32, 0, (DPS_SPAN_WORDS - 32) * sizeof(dps_span_buf[0]));
}

static uint32_t dps_span_mask(uint32_t idx)
{
    switch (idx & 3)
    {
        case 0: case 1: return UINT32_C(0xffffffff);
        case 2:         return UINT32_C(0x000000ff);
        default:        return 0;
    }
}

void read_dps_regs(void* opaque, uint32_t address, uint32_t* value)
{
    struct rdp_core* dp = (struct rdp_core*)opaque;
    uint32_t reg = dps_reg(address);

    if (reg >= DPS_REGS_COUNT) {
        *value = 0;
        return;
    }

    if (reg == DPS_BUFTEST_DATA_REG)
    {
        uint32_t idx = dp->dps_regs[DPS_BUFTEST_ADDR_REG] & (DPS_SPAN_WORDS - 1);
        dps_materialize();
        *value = (dp->dps_regs[DPS_TEST_MODE_REG] & 1)
               ? (dps_span_buf[idx] & dps_span_mask(idx)) : 0;
        return;
    }

    *value = dp->dps_regs[reg];
}

void write_dps_regs(void* opaque, uint32_t address, uint32_t value, uint32_t mask)
{
    struct rdp_core* dp = (struct rdp_core*)opaque;
    uint32_t reg = dps_reg(address);

    if (reg >= DPS_REGS_COUNT)
        return;

    masked_write(&dp->dps_regs[reg], value, mask);

    if (dps_hook_arm)
        dps_hook_arm();

    if (reg == DPS_BUFTEST_ADDR_REG)
        dp->dps_regs[reg] &= DPS_SPAN_WORDS - 1;
    else if (reg == DPS_BUFTEST_DATA_REG && (dp->dps_regs[DPS_TEST_MODE_REG] & 1))
    {
        uint32_t idx = dp->dps_regs[DPS_BUFTEST_ADDR_REG] & (DPS_SPAN_WORDS - 1);
        /* a manual store lands on top of any drawn image */
        dps_materialize();
        dps_span_buf[idx] = dp->dps_regs[reg] & dps_span_mask(idx);
    }
}

void rdp_interrupt_event(void* opaque)
{
    struct rdp_core* dp = (struct rdp_core*)opaque;

    raise_rcp_interrupt(dp->mi, MI_INTR_DP);
}

