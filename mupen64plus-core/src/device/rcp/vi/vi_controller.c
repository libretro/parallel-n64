/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - vi_controller.c                                         *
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

#include "vi_controller.h"
#include "vi_pace.h"

#include <string.h>

#include "api/m64p_types.h"
#include "device/memory/m64p_memory.h"
#include "device/r4300/r4300_core.h"
#include "device/rcp/mi/mi_controller.h"
#include "main/main.h"
#include "plugin/plugin.h"

unsigned int vi_clock_from_tv_standard(m64p_system_type tv_standard)
{
    switch(tv_standard)
    {
    case SYSTEM_PAL:
        return 49656530;
    case SYSTEM_MPAL:
        return 48628316;
    case SYSTEM_NTSC:
    default:
        return 48681812;
    }
}

unsigned int vi_expected_refresh_rate_from_tv_standard(m64p_system_type tv_standard)
{
    switch (tv_standard)
    {
    case SYSTEM_PAL:
        return 50;
    case SYSTEM_NTSC:
    case SYSTEM_MPAL:
    default:
        return 60;
    }
}

/* The refresh rate the VI is actually being emulated at, in Hz.
 *
 * The frame period is vi->delay counts of the VI clock, and delay is derived
 * from the game's programmed V_SYNC:
 *
 *   count_per_scanline = (clock / expected_refresh_rate) / (V_SYNC + 1)
 *   delay              = (V_SYNC + 1) * count_per_scanline
 *
 * The integer division in the first step truncates, so delay lands slightly
 * under clock/expected_refresh_rate and the emulated rate lands slightly
 * over the nominal 60 or 50 - for a standard NTSC V_SYNC of 0x20D that is
 * 48681812 / 811125 = 60.0176 Hz, not 60.
 *
 * Returns 0 before the game has programmed V_SYNC, when there is no frame
 * period to report yet. */
double vi_actual_refresh_rate(const struct vi_controller* vi)
{
    if (vi == NULL || vi->delay == 0)
        return 0.0;

    return vi_pace_refresh_rate(vi->clock, vi->delay, vi->pace_rate, vi->pace_cpu);
}

/* Counts in a scanline for the V_SYNC programmed */
static unsigned int vi_count_per_scanline(const struct vi_controller* vi)
{
    /* (the core option's own count for a scanline is the console's too) */
    if (CountPerScanlineOverride)
        return (unsigned int)vi_pace_counts(CountPerScanlineOverride,
                60, vi->pace_cpu);
    return vi_pace_count_per_scanline(vi->clock, vi->expected_refresh_rate,
            vi->regs[VI_V_SYNC_REG], vi->pace_cpu);
}

int vi_set_pace(struct vi_controller* vi, unsigned int rate, unsigned int cpu_percent)
{
    int changed;

    if (rate < 60)
        rate = 60;
    if (cpu_percent < 100)
        cpu_percent = 100;
    changed = vi->pace_rate != rate || vi->pace_cpu != cpu_percent;
    vi->pace_rate = rate;
    vi->pace_cpu  = cpu_percent;
    /* The field's length at this pace, whether or not the pace changed: a
     * savestate brings the length it was made with. What is left of the
     * field under way is as long outside the machine as it was going to
     * be: left at the old pace's counts it would be several fields' time
     * of everything else, the DAC's playing among it. */
    if (vi->delay != 0 && (!CountPerScanlineOverride || vi->regs[VI_V_SYNC_REG] != 0))
    {
        unsigned int was = vi->delay;

        vi->count_per_scanline = vi_count_per_scanline(vi);
        vi->delay = (vi->regs[VI_V_SYNC_REG] + 1) * vi->count_per_scanline;
        if (vi->delay != was && vi->delay != 0)
        {
            struct cp0* cp0 = &vi->mi->r4300->cp0;
            unsigned int* next_vi;

            cp0_update_count(vi->mi->r4300);
            next_vi = get_event(&cp0->q, VI_INT);
            if (next_vi != NULL
                    && (int)(*next_vi - r4300_cp0_regs(cp0)[CP0_COUNT_REG]) > 0)
            {
                uint64_t left = *next_vi - r4300_cp0_regs(cp0)[CP0_COUNT_REG];

                left = left * vi->delay / was;
                remove_event(&cp0->q, VI_INT);
                add_interrupt_event(cp0, VI_INT,
                        left > 0xffffffffu ? 0xffffffffu : (unsigned int)left);
            }
        }
    }
    return changed;
}

void set_vi_vertical_interrupt(struct vi_controller* vi)
{
    if (!get_event(&vi->mi->r4300->cp0.q, VI_INT) && (vi->regs[VI_V_INTR_REG] < vi->regs[VI_V_SYNC_REG]))
    {
        cp0_update_count(vi->mi->r4300);
        add_interrupt_event(&vi->mi->r4300->cp0, VI_INT, vi->delay);
    }
}

void init_vi(struct vi_controller* vi, unsigned int clock, unsigned int expected_refresh_rate,
             struct mi_controller* mi, struct rdp_core* dp)
{
    vi->clock = clock;
    vi->expected_refresh_rate = expected_refresh_rate;
    vi->pace_rate = 60;
    vi->pace_cpu = 100;
    vi->mi = mi;
    vi->dp = dp;
}

void poweron_vi(struct vi_controller* vi)
{
    memset(vi->regs, 0, VI_REGS_COUNT*sizeof(uint32_t));
    vi->field = 0;
    if(!CountPerScanlineOverride) {
        vi->delay = 0;
        vi->count_per_scanline = 0;
    } else {
        vi->delay = 5000;
        vi->count_per_scanline = CountPerScanlineOverride;
    }
}

void read_vi_regs(void* opaque, uint32_t address, uint32_t* value)
{
    struct vi_controller* vi = (struct vi_controller*)opaque;
    uint32_t reg = vi_reg(address);
    const uint32_t* cp0_regs = r4300_cp0_regs(&vi->mi->r4300->cp0);

    if (reg >= VI_REGS_COUNT) {
        *value = 0;
        return;
    }

    if (reg == VI_CURRENT_REG)
    {
        uint32_t* next_vi = get_event(&vi->mi->r4300->cp0.q, VI_INT);
        if (next_vi != NULL && vi->count_per_scanline != 0) {
            cp0_update_count(vi->mi->r4300);
            vi->regs[VI_CURRENT_REG] = (vi->delay - (*next_vi - cp0_regs[CP0_COUNT_REG])) / vi->count_per_scanline;

            /* wrap around VI_CURRENT_REG if needed */
            if (vi->regs[VI_CURRENT_REG] >= vi->regs[VI_V_SYNC_REG])
                vi->regs[VI_CURRENT_REG] -= vi->regs[VI_V_SYNC_REG];
        }

        /* update current field */
        vi->regs[VI_CURRENT_REG] = (vi->regs[VI_CURRENT_REG] & (~1)) | vi->field;
    }

    *value = vi->regs[reg];
}

void write_vi_regs(void* opaque, uint32_t address, uint32_t value, uint32_t mask)
{
    struct vi_controller* vi = (struct vi_controller*)opaque;
    uint32_t reg = vi_reg(address);

    if (reg >= VI_REGS_COUNT)
        return;

    switch(reg)
    {
    case VI_STATUS_REG:
        if ((vi->regs[VI_STATUS_REG] & mask) != (value & mask))
        {
            masked_write(&vi->regs[VI_STATUS_REG], value, mask);
            gfx.viStatusChanged();
        }
        return;

    case VI_WIDTH_REG:
        if ((vi->regs[VI_WIDTH_REG] & mask) != (value & mask))
        {
            masked_write(&vi->regs[VI_WIDTH_REG], value, mask);
            gfx.viWidthChanged();
        }
        return;

    case VI_CURRENT_REG:
        clear_rcp_interrupt(vi->mi, MI_INTR_VI);
        return;

    case VI_V_SYNC_REG:
        /* V_SYNC is a 10-bit register.  Keeping the upper bits let a
         * stray all-ones write make the line count wrap to zero and divide
         * by it below. */
        if ((vi->regs[VI_V_SYNC_REG] & mask) != (value & mask & UINT32_C(0x3ff)))
        {
            masked_write(&vi->regs[VI_V_SYNC_REG], value, mask);
            vi->regs[VI_V_SYNC_REG] &= UINT32_C(0x3ff);
            vi->count_per_scanline = vi_count_per_scanline(vi);
            vi->delay = (vi->regs[VI_V_SYNC_REG] + 1) * vi->count_per_scanline;
            set_vi_vertical_interrupt(vi);
        }
        return;

    case VI_V_INTR_REG:
        masked_write(&vi->regs[VI_V_INTR_REG], value, mask);
        set_vi_vertical_interrupt(vi);
        return;

    case VI_ORIGIN_REG:
        /* ORIGIN is a 24-bit register: a game may write a KSEG0 or KSEG1
         * address (0xa0100000) and reads back the RDRAM one. Keeping the
         * upper bits left the renderers looking for a frame buffer at an
         * address none of them draws to. */
        masked_write(&vi->regs[VI_ORIGIN_REG], value, mask);
        vi->regs[VI_ORIGIN_REG] &= UINT32_C(0xffffff);
        return;
    }

    masked_write(&vi->regs[reg], value, mask);
}

void vi_vertical_interrupt_event(void* opaque)
{
    struct vi_controller* vi = (struct vi_controller*)opaque;
    if (vi->dp->do_on_unfreeze & DELAY_DP_INT)
        vi->dp->do_on_unfreeze |= DELAY_UPDATESCREEN;
    else
        gfx.updateScreen();

    /* allow main module to do things on VI event */
    new_vi();

    /* toggle vi field if in interlaced mode */
    vi->field ^= (vi->regs[VI_STATUS_REG] >> 6) & 0x1;

    /* schedule next vertical interrupt */
    if(CountPerScanlineOverride) {
        if (vi->regs[VI_V_SYNC_REG] == 0)
            vi->delay = 500000;
        else
            vi->delay = (vi->regs[VI_V_SYNC_REG] + 1) * vi->count_per_scanline;
    }

    uint32_t next_vi = *get_event(&vi->mi->r4300->cp0.q, VI_INT) + vi->delay;
    remove_interrupt_event(&vi->mi->r4300->cp0);
    add_interrupt_event_count(&vi->mi->r4300->cp0, VI_INT, next_vi);

    /* trigger interrupt */
    raise_rcp_interrupt(vi->mi, MI_INTR_VI);
}

