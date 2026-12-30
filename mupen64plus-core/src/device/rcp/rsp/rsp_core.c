int g_rsp_task_consumes_dp;
#include <stdio.h>
#include <stdlib.h>
/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - rsp_core.c                                              *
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

#include <stdio.h>
#include <stdlib.h>
#include "rsp_core.h"

#include <string.h>

#include "device/memory/m64p_memory.h"
#include "device/r4300/r4300_core.h"
#include "device/rcp/mi/mi_controller.h"
#include "device/rcp/rdp/rdp_core.h"
#include "device/rcp/ri/ri_controller.h"
#include "device/rdram/rdram.h"
#include "main/main.h"
#if defined(PROFILE)
#include "main/profile.h"
#endif
#include "plugin/plugin.h"
#include "api/callbacks.h"
#include "sp_dma_row.h"

/* An RSP DMA into RDRAM can overwrite code the CPU recompiler has already
 * translated, as a PI DMA can.  Only the part of a row inside RDRAM is
 * written. */
static void sp_dma_invalidate(struct rsp_core* sp, uint32_t start, uint32_t length)
{
    length = sp_dma_row_inside((uint32_t)sp->ri->rdram->dram_size, start, length);
    if (length == 0)
        return;
    invalidate_r4300_cached_code(sp->mi->r4300, R4300_KSEG0 + start, length);
    invalidate_r4300_cached_code(sp->mi->r4300, R4300_KSEG1 + start, length);
}

static void do_sp_dma(struct rsp_core* sp, const struct sp_dma* dma)
{
    unsigned int j;

    unsigned int l = dma->length;

    unsigned int length = ((l & 0xfff) | 7) + 1;
    unsigned int count = ((l >> 12) & 0xff) + 1;
    unsigned int skip = ((l >> 20) & 0xff8);

    /* the transfer stays inside the 4 KiB bank bit 12 picks; the skip
     * falls between rows, not after the last one */
    unsigned int bank = dma->memaddr & 0x1000;
    unsigned int memaddr = dma->memaddr & 0xff8;
    unsigned int dramaddr = dma->dramaddr & 0xfffff8;

    unsigned char *spmem = (unsigned char*)sp->mem + bank;
    unsigned char *dram = (unsigned char*)sp->ri->rdram->dram;

    uint32_t dram_size = (uint32_t)sp->ri->rdram->dram_size;

    if (dma->dir == SP_DMA_READ)
    {
        for(j=0; j<count; j++) {
            if (j != 0)
                dramaddr = (dramaddr + skip) & 0xfffff8;
            sp_dma_row_write(spmem, memaddr, dram, dram_size, dramaddr, length);
            memaddr += length;
            dramaddr += length;
            if (dramaddr <= 0x800000)
                post_framebuffer_write(&sp->dp->fb, dramaddr - length, length);
            sp_dma_invalidate(sp, dramaddr - length, length);
        }
    }
    else
    {
        for(j=0; j<count; j++) {
            if (j != 0)
                dramaddr = (dramaddr + skip) & 0xfffff8;
            if (dramaddr < 0x800000)
                pre_framebuffer_read(&sp->dp->fb, dramaddr);

            sp_dma_row_read(spmem, memaddr, dram, dram_size, dramaddr, length);
            memaddr += length;
            dramaddr += length;
        }
    }

    /* both length registers read back the finished transfer: the skip,
     * a zero count and a 0xff8 length */
    sp->regs[SP_MEM_ADDR_REG] = bank | (memaddr & 0xff8);
    sp->regs[SP_DRAM_ADDR_REG] = dramaddr & 0xfffff8;
    sp->regs[SP_RD_LEN_REG] = (l & 0xff800000) | 0xff8;
    sp->regs[SP_WR_LEN_REG] = (l & 0xff800000) | 0xff8;

    /* schedule end of dma event */
    cp0_update_count(sp->mi->r4300);
    add_interrupt_event(&sp->mi->r4300->cp0, RSP_DMA_EVT, (count * length) / 8);
}

static void fifo_push(struct rsp_core* sp, uint32_t dir)
{
    if (sp->regs[SP_DMA_FULL_REG])
    {
        DebugMessage(M64MSG_WARNING, "RSP DMA attempted but FIFO queue already full.");
        return;
    }

    if (sp->regs[SP_DMA_BUSY_REG])
    {
        sp->fifo[1].dir = dir;
        sp->fifo[1].length = dir == SP_DMA_READ ? sp->regs[SP_WR_LEN_REG] : sp->regs[SP_RD_LEN_REG];
        sp->fifo[1].memaddr = sp->regs[SP_MEM_ADDR_REG];
        sp->fifo[1].dramaddr = sp->regs[SP_DRAM_ADDR_REG];
        sp->regs[SP_DMA_FULL_REG] = 1;
        sp->regs[SP_STATUS_REG] |= SP_STATUS_DMA_FULL;
    }
    else
    {
        sp->fifo[0].dir = dir;
        sp->fifo[0].length = dir == SP_DMA_READ ? sp->regs[SP_WR_LEN_REG] : sp->regs[SP_RD_LEN_REG];
        sp->fifo[0].memaddr = sp->regs[SP_MEM_ADDR_REG];
        sp->fifo[0].dramaddr = sp->regs[SP_DRAM_ADDR_REG];
        sp->regs[SP_DMA_BUSY_REG] = 1;
        sp->regs[SP_STATUS_REG] |= SP_STATUS_DMA_BUSY;

        do_sp_dma(sp, &sp->fifo[0]);
    }
}

static void fifo_pop(struct rsp_core* sp)
{
    if (sp->regs[SP_DMA_FULL_REG])
    {
        sp->fifo[0].dir = sp->fifo[1].dir;
        sp->fifo[0].length = sp->fifo[1].length;
        sp->fifo[0].memaddr = sp->fifo[1].memaddr;
        sp->fifo[0].dramaddr = sp->fifo[1].dramaddr;
        sp->regs[SP_DMA_FULL_REG] = 0;
        sp->regs[SP_STATUS_REG] &= ~SP_STATUS_DMA_FULL;

        do_sp_dma(sp, &sp->fifo[0]);
    }
    else
    {
        sp->regs[SP_DMA_BUSY_REG] = 0;
        sp->regs[SP_STATUS_REG] &= ~SP_STATUS_DMA_BUSY;
    }
}

/* A program that waits for its next turn does not get it */
static void rsp_leave_task(struct rsp_core* sp)
{
    if (!sp->rsp_task_locked)
        return;
    sp->rsp_task_locked = 0;
    sp->mi->r4300->cp0.interrupt_unsafe_state &= ~INTR_UNSAFE_RSP;
    remove_event(&sp->mi->r4300->cp0.q, SP_INT);
}

static void update_sp_status(struct rsp_core* sp, uint32_t w)
{
    /* clear / set halt */
    if ((w & 0x3) == 0x1) sp->regs[SP_STATUS_REG] &= ~SP_STATUS_HALT;
    if ((w & 0x3) == 0x2) sp->regs[SP_STATUS_REG] |= SP_STATUS_HALT;

    /* clear broke */
    if (w & 0x4) sp->regs[SP_STATUS_REG] &= ~SP_STATUS_BROKE;

    /* clear SP interrupt */
    if ((w & 0x18) == 0x8)
    {
        clear_rcp_interrupt(sp->mi, MI_INTR_SP);
    }
    /* set SP interrupt */
    if ((w & 0x18) == 0x10)
    {
        signal_rcp_interrupt(sp->mi, MI_INTR_SP);
    }

    /* clear / set single step */
    if ((w & 0x60) == 0x20) sp->regs[SP_STATUS_REG] &= ~SP_STATUS_SSTEP;
    if ((w & 0x60) == 0x40) sp->regs[SP_STATUS_REG] |= SP_STATUS_SSTEP;

    /* clear / set interrupt on break */
    if ((w & 0x180) == 0x80) sp->regs[SP_STATUS_REG] &= ~SP_STATUS_INTR_BREAK;
    if ((w & 0x180) == 0x100) sp->regs[SP_STATUS_REG] |= SP_STATUS_INTR_BREAK;

    /* clear / set signal 0 */
    if ((w & 0x600) == 0x200) sp->regs[SP_STATUS_REG] &= ~SP_STATUS_SIG0;
    if ((w & 0x600) == 0x400) sp->regs[SP_STATUS_REG] |= SP_STATUS_SIG0;

    /* clear / set signal 1 */
    if ((w & 0x1800) == 0x800) sp->regs[SP_STATUS_REG] &= ~SP_STATUS_SIG1;
    if ((w & 0x1800) == 0x1000) sp->regs[SP_STATUS_REG] |= SP_STATUS_SIG1;

    /* clear / set signal 2 */
    if ((w & 0x6000) == 0x2000) sp->regs[SP_STATUS_REG] &= ~SP_STATUS_SIG2;
    if ((w & 0x6000) == 0x4000) sp->regs[SP_STATUS_REG] |= SP_STATUS_SIG2;

    /* clear / set signal 3 */
    if ((w & 0x18000) == 0x8000) sp->regs[SP_STATUS_REG] &= ~SP_STATUS_SIG3;
    if ((w & 0x18000) == 0x10000) sp->regs[SP_STATUS_REG] |= SP_STATUS_SIG3;

    /* clear / set signal 4 */
    if ((w & 0x60000) == 0x20000) sp->regs[SP_STATUS_REG] &= ~SP_STATUS_SIG4;
    if ((w & 0x60000) == 0x40000) sp->regs[SP_STATUS_REG] |= SP_STATUS_SIG4;

    /* clear / set signal 5 */
    if ((w & 0x180000) == 0x80000) sp->regs[SP_STATUS_REG] &= ~SP_STATUS_SIG5;
    if ((w & 0x180000) == 0x100000) sp->regs[SP_STATUS_REG] |= SP_STATUS_SIG5;

    /* clear / set signal 6 */
    if ((w & 0x600000) == 0x200000) sp->regs[SP_STATUS_REG] &= ~SP_STATUS_SIG6;
    if ((w & 0x600000) == 0x400000) sp->regs[SP_STATUS_REG] |= SP_STATUS_SIG6;

    /* clear / set signal 7 */
    if ((w & 0x1800000) == 0x800000) sp->regs[SP_STATUS_REG] &= ~SP_STATUS_SIG7;
    if ((w & 0x1800000) == 0x1000000) sp->regs[SP_STATUS_REG] |= SP_STATUS_SIG7;

    /* Told to go on by one instruction, it stops after it, and what it ran
     * ends there: that is how the boot code gets rid of a program that a
     * reset caught halfway. No plugin runs a single instruction, so what this
     * one does is left out. */
    if ((sp->regs[SP_STATUS_REG] & (SP_STATUS_SSTEP | SP_STATUS_HALT)) == SP_STATUS_SSTEP)
    {
        rsp_leave_task(sp);
        sp->regs2[SP_PC_REG] = (sp->regs2[SP_PC_REG] & ~UINT32_C(0xfff))
                             | ((sp->regs2[SP_PC_REG] + 4) & 0xffc);
        sp->regs[SP_STATUS_REG] |= SP_STATUS_HALT;
        return;
    }

    /* A task that has run still owns the SP until its SP_INT event
     * delivers the completion (and re-exposes HALT/BROKE).  A CLR_HALT or
     * CLR_BROKE landing before that must not run the same task again. */
    if (get_event(&sp->mi->r4300->cp0.q, SP_INT)) return;
    if (!((w & 0x3) == 1) && !(w & 0x4) && !sp->rsp_task_locked)
        return;

    if (!(sp->regs[SP_STATUS_REG] & SP_STATUS_HALT))
        do_SP_Task(sp);
}

void init_rsp(struct rsp_core* sp,
              uint32_t* sp_mem,
              struct mi_controller* mi,
              struct rdp_core* dp,
              struct ri_controller* ri)
{
    sp->mem = sp_mem;
    sp->mi = mi;
    sp->dp = dp;
    sp->ri = ri;
}

void poweron_rsp(struct rsp_core* sp)
{
    memset(sp->mem, 0, SP_MEM_SIZE);
    memset(sp->regs, 0, SP_REGS_COUNT*sizeof(uint32_t));
    memset(sp->regs2, 0, SP_REGS2_COUNT*sizeof(uint32_t));
    memset(sp->fifo, 0, SP_DMA_FIFO_SIZE*sizeof(struct sp_dma));

    sp->rsp_task_locked = 0;
    sp->mi->r4300->cp0.interrupt_unsafe_state &= ~INTR_UNSAFE_RSP;
    sp->regs[SP_STATUS_REG] = 1;
    sp->regs[SP_RD_LEN_REG] = 0xff8;
    sp->regs[SP_WR_LEN_REG] = 0xff8;
}


void nmi_rsp(struct rsp_core* sp)
{
    rsp_leave_task(sp);
    sp->regs[SP_DMA_FULL_REG] = 0;
    sp->regs[SP_DMA_BUSY_REG] = 0;
    sp->regs[SP_STATUS_REG] &= ~(SP_STATUS_DMA_FULL | SP_STATUS_DMA_BUSY);
}

void read_rsp_mem(void* opaque, uint32_t address, uint32_t* value)
{
    struct rsp_core* sp = (struct rsp_core*)opaque;
    uint32_t addr = rsp_mem_address(address);

    *value = sp->mem[addr];
}

void write_rsp_mem(void* opaque, uint32_t address, uint32_t value, uint32_t mask)
{
    struct rsp_core* sp = (struct rsp_core*)opaque;
    uint32_t addr = rsp_mem_address(address);

    /* The RCP takes a word, whatever the store: one of less has its register
     * shifted to where it goes, and fills the rest */
    sp->mem[addr] = value;
}


void read_rsp_regs(void* opaque, uint32_t address, uint32_t* value)
{
    struct rsp_core* sp = (struct rsp_core*)opaque;
    uint32_t reg = rsp_reg(address);

    if (reg >= SP_REGS_COUNT) {
        *value = 0;
        return;
    }

    *value = sp->regs[reg];

    if (reg == SP_SEMAPHORE_REG)
    {
        sp->regs[SP_SEMAPHORE_REG] = 1;
    }
}

void write_rsp_regs(void* opaque, uint32_t address, uint32_t value, uint32_t mask)
{
    struct rsp_core* sp = (struct rsp_core*)opaque;
    uint32_t reg = rsp_reg(address);

    if (reg >= SP_REGS_COUNT)
        return;

    switch(reg)
    {
    case SP_STATUS_REG:
        update_sp_status(sp, value & mask);
    case SP_DMA_FULL_REG:
    case SP_DMA_BUSY_REG:
        return;
    }

    masked_write(&sp->regs[reg], value, mask);

    switch(reg)
    {
    case SP_MEM_ADDR_REG:
        sp->regs[SP_MEM_ADDR_REG] &= 0x1ff8;
        break;
    case SP_DRAM_ADDR_REG:
        sp->regs[SP_DRAM_ADDR_REG] &= 0xfffff8;
        break;
    case SP_RD_LEN_REG:
        fifo_push(sp, SP_DMA_WRITE);
        break;
    case SP_WR_LEN_REG:
        fifo_push(sp, SP_DMA_READ);
        break;
    case SP_SEMAPHORE_REG:
        sp->regs[SP_SEMAPHORE_REG] = 0;
        break;
    }
}


void read_rsp_regs2(void* opaque, uint32_t address, uint32_t* value)
{
    struct rsp_core* sp = (struct rsp_core*)opaque;
    uint32_t reg = rsp_reg2(address);

    if (reg >= SP_REGS2_COUNT) {
        *value = 0;
        return;
    }

    *value = sp->regs2[reg];

    if (reg == SP_PC_REG)
        *value &= 0xffc;

}

void write_rsp_regs2(void* opaque, uint32_t address, uint32_t value, uint32_t mask)
{
    struct rsp_core* sp = (struct rsp_core*)opaque;
    uint32_t reg = rsp_reg2(address);

    if (reg >= SP_REGS2_COUNT)
        return;

    if (reg == SP_PC_REG)
        mask &= 0xffc;

    masked_write(&sp->regs2[reg], value, mask);
}

static int l_zb_shadow_armed = 1;
static unsigned l_zb_fresh_n;

/* Debug switches for the oracle tools, read from the environment once
 * rather than on every task. */
static struct
{
    int read;
    int gfx_cap_set;
    unsigned gfx_cap;          /* HARNESS_GFX_CAP: graphics task to dump */
    const char *gfx_cap_file;  /* HARNESS_GFX_CAP_FILE */
    int zb_shadow_set;
    unsigned zb_shadow;        /* ZB_SHADOW: fresh BOSS task to shadow */
    int zb_end_set;
    unsigned zb_end;           /* ZB_SHADOW_END: shadow at task end */
} l_rsp_env;

static void rsp_read_env(void)
{
    const char *v;

    if (l_rsp_env.read)
        return;
    l_rsp_env.read = 1;
    if ((v = getenv("HARNESS_GFX_CAP")) != NULL) {
        l_rsp_env.gfx_cap_set = 1;
        l_rsp_env.gfx_cap = (unsigned)strtoul(v, NULL, 0);
        l_rsp_env.gfx_cap_file = getenv("HARNESS_GFX_CAP_FILE");
    }
    if ((v = getenv("ZB_SHADOW")) != NULL) {
        l_rsp_env.zb_shadow_set = 1;
        l_rsp_env.zb_shadow = (unsigned)strtoul(v, NULL, 0);
    }
    if ((v = getenv("ZB_SHADOW_END")) != NULL) {
        l_rsp_env.zb_end_set = 1;
        l_rsp_env.zb_end = (unsigned)strtoul(v, NULL, 0);
    }
}

void do_SP_Task(struct rsp_core* sp)
{
    uint32_t save_pc = sp->regs2[SP_PC_REG] & ~0xfff;

    /* BROKE is of the program before, unless the CPU cleared it: without it,
     * only this one's own break ends the run */
    uint32_t broke = sp->regs[SP_STATUS_REG] & SP_STATUS_BROKE;

    uint32_t sp_delay_time;
    int polled = 0;

    sp->regs[SP_STATUS_REG] &= ~SP_STATUS_BROKE;

    rsp_read_env();

    if (sp->mem[0xfc0/4] == 1)
    {
        {
            static unsigned g1;
            if (l_rsp_env.gfx_cap_set && g1 == l_rsp_env.gfx_cap) {
                const char *fn = l_rsp_env.gfx_cap_file;
                FILE *f = fopen(fn ? fn : "/tmp/gfx_rdram.bin", "wb");
                if (f) { fwrite(sp->ri->rdram->dram, 1, 0x800000, f);
                         fwrite(sp->mem, 1, 0x2000, f); fclose(f); }
            }
            g1++;
        }
        unprotect_framebuffers(&sp->dp->fb);

        /* zboss shadow: on each fresh BOSS graphics task under the LLE,
         * run the HLE walker read-only over the same state and dump its
         * stream for oracle comparison (env ZB_SHADOW). Freshness =
         * first gfx dispatch after the previous task broke. */
        if (l_rsp_env.zb_shadow_set && l_zb_shadow_armed)
        {
            extern int angrylion_zboss_shadow(unsigned char *rdram,
                                              unsigned int rdram_size,
                                              unsigned char *dmem);
            unsigned want = l_rsp_env.zb_shadow;
            l_zb_shadow_armed = 0;
            l_zb_fresh_n++;
            if ((want == 0 || l_zb_fresh_n == want)
                && !l_rsp_env.zb_end_set)
                angrylion_zboss_shadow((unsigned char*)sp->ri->rdram->dram,
                                       0x800000u,
                                       (unsigned char*)sp->mem);
        }

        /* Tell the graphics plugin's CheckInterrupts that the DP interrupt
         * its rdp_sync_full raises will be picked up below, so it should
         * leave the bit alone. */
        g_rsp_task_consumes_dp = 1;

        //gfx.processDList();
        sp->regs2[SP_PC_REG] &= 0xfff;
#if defined(PROFILE)
        timed_section_start(TIMED_SECTION_GFX);
#endif
        rsp.doRspCycles(0xffffffff);
#if defined(PROFILE)
        timed_section_end(TIMED_SECTION_GFX);
#endif
        sp->regs2[SP_PC_REG] |= save_pc;
        new_frame();

        g_rsp_task_consumes_dp = 0;

        if (sp->mi->regs[MI_INTR_REG] & MI_INTR_DP)
        {
            sp->mi->regs[MI_INTR_REG] &= ~MI_INTR_DP;
            if (sp->dp->dpc_regs[DPC_STATUS_REG] & DPC_STATUS_FREEZE) {
                sp->dp->do_on_unfreeze |= DELAY_DP_INT;
            } else {
                /* Defer the DP interrupt past the submitting task:
                 * BOSS Game Studios titles measure the interval during
                 * boot (three samples against a floor around 0x2000
                 * count units) and leave the 3D renderer unregistered
                 * when the RDP looks impossibly fast, which a same
                 * cycle raise does.
                 *
                 * The interval stays fixed. Scaling it by the emitted
                 * byte count -- which this modelled once -- reads well
                 * but measures badly: the intro movie drives a
                 * persistent streaming task whose per frame handshakes
                 * the CPU paces, and stretching the completion of the
                 * large submissions around it moved the microcode's
                 * park and release off the CPU's cadence. Sampling the
                 * task dispatches per field across the movie handover
                 * (World Driver Championship, fields 256 to 260)
                 * against the interpreter puts the scaled model at
                 * 803/808/610 where the reference runs 802/805/740,
                 * and the field the reference spends entirely in the
                 * server's spin does not happen at all; the fixed
                 * interval reproduces 802/805/740 and the game keeps
                 * feeding the movie instead of dropping into the
                 * garbage submission that followed. */
                cp0_update_count(sp->mi->r4300);
                add_interrupt_event(&sp->mi->r4300->cp0, DP_INT, 4000);
            }
        }
        sp_delay_time = 1000;

        protect_framebuffers(&sp->dp->fb);
    }
    else if (sp->mem[0xfc0/4] == 2)
    {
        //audio.processAList();
        sp->regs2[SP_PC_REG] &= 0xfff;
#if defined(PROFILE)
        timed_section_start(TIMED_SECTION_AUDIO);
#endif
        rsp_audio.doRspCycles(0xffffffff);
#if defined(PROFILE)
        timed_section_end(TIMED_SECTION_AUDIO);
#endif
        sp->regs2[SP_PC_REG] |= save_pc;

        /* An unfinished slice is only a pause, not a whole task: F-Zero X
         * Expansion Kit's sound pauses some 200 times a field. */
        sp_delay_time = (sp->regs[SP_STATUS_REG] & (SP_STATUS_HALT | SP_STATUS_BROKE))
                      ? 4000 : 1000;
    }
    else
    {
        sp->regs2[SP_PC_REG] &= 0xfff;
        rsp.doRspCycles(0xffffffff);
        sp->regs2[SP_PC_REG] |= save_pc;

        sp_delay_time = 0;
    }

    sp->rsp_task_locked = 0;
    sp->mi->r4300->cp0.interrupt_unsafe_state &= ~INTR_UNSAFE_RSP;
    if ((sp->regs[SP_STATUS_REG] & (SP_STATUS_HALT | SP_STATUS_BROKE)) == 0)
    {
        /* Incomplete (streaming) task: schedule the self-sustaining pump
         * event directly instead of riding MI_INTR_SP as its carrier.
         * Consuming the register bit here swallowed any interrupt the
         * task itself raised mid-flight: the BOSS Game Studios
         * microcode's WAITSIGNAL handshake (World Driver Championship,
         * Stunt Racer 64) raises SIG3 plus the SP interrupt and then
         * suspends until the CPU clears the signal. With the bit
         * cleared before the CPU's handler could read MI_INTR_REG the
         * handler found no interrupt source, SIG3 was never cleared,
         * every game thread ended up parked in osRecvMesg, and the race
         * transition sat on a black screen -- under the HLE walker and
         * the LLE fallback alike (the microcode's own status write
         * lands in update_sp_status and was consumed the same way).
         * A task-raised MI_INTR_SP now stays asserted for the CPU to
         * service while the pump keeps re-dispatching the task. */
        sp->rsp_task_locked = 1;
        sp->mi->r4300->cp0.interrupt_unsafe_state |= INTR_UNSAFE_RSP;
        cp0_update_count(sp->mi->r4300);
        add_interrupt_event(&sp->mi->r4300->cp0, SP_INT, sp_delay_time);
    }
    else if (!(sp->regs[SP_STATUS_REG] & SP_STATUS_BROKE))
    {
        /* The program halted itself: that is all there is to see of it, and
         * it goes on from there when the CPU says so. */
        polled = 1;
    }
    else if (sp->mi->regs[MI_INTR_REG] & MI_INTR_SP)
    {
        cp0_update_count(sp->mi->r4300);
        /* A completing task must deliver its break ONCE, at
         * +sp_delay_time, with the status bits and the interrupt
         * paired: the tail below clears TASKDONE|BROKE|HALT and the
         * deferred event re-exposes them together with the raise.
         * Consume the bit rsp_break set so the break does not ALSO
         * deliver an early edge now: status-polling games acknowledge
         * that early interrupt, find no status, and dismiss it, while
         * schedulers that trust the interrupt count it twice --
         * Gauntlet Legends' RSP scheduler pairs completion messages
         * with in-flight tasks positionally, retired one task too many
         * on the duplicate, popped an empty slot without a NULL check
         * and parked its dispatcher in a blocking osSendMesg on a NULL
         * queue: the scene-change deadlock. The same duplicate also
         * deadlocked its cxd4 LLE fallback at the Midway logo, closing
         * the GLideN64 path entirely, and produced Lego Racers' and
         * Paperboy's random polygons (display lists reused mid-build).
         * Only the break's own edge may be withdrawn, and only the
         * deferred event can replay it: rsp_interrupt_event re-raises
         * iff SP_STATUS_INTR_BREAK is set.  With INTR_BREAK clear the
         * break raised nothing, so a pending bit here can only be a
         * task-raised interrupt -- libdragon's rspq runs with
         * INTR_BREAK off ("we don't need it"), raises syncpoints via
         * SET_INTR mid-slice and then breaks idle in the same
         * doRspCycles slice, landing exactly here.  Consuming that bit
         * destroys the syncpoint (nothing replays it) and every
         * rspq_syncpoint_wait times out; keep it asserted for the CPU,
         * as the incomplete branch does.  With INTR_BREAK set, a
         * task-raised edge in the same slice as the break coalesces
         * into the single deferred delivery -- the CPU could not have
         * run between them, so the two edges were never separable
         * here.
         *
         * Withdrawing the edge must also withdraw its delivery
         * machinery: the raise queued a CHECK_INT (count = now, queue
         * front) whose handler takes the interrupt exception
         * unconditionally.  Clearing the cause line alone leaves that
         * node to fire as a source-less exception the moment the CPU
         * resumes -- once per completing task.  Cancel it when nothing
         * else is pending on the line; if another MI source is still
         * pending, clear_rcp_interrupt has re-asserted IP2 and the
         * node stays meaningful for that source. */
        if (sp->regs[SP_STATUS_REG] & SP_STATUS_INTR_BREAK)
        {
            clear_rcp_interrupt(sp->mi, MI_INTR_SP);
            if ((sp->mi->regs[MI_INTR_REG] & sp->mi->regs[MI_INTR_MASK_REG]) == 0)
                remove_event(&sp->mi->r4300->cp0.q, CHECK_INT);
        }
        add_interrupt_event(&sp->mi->r4300->cp0, SP_INT, sp_delay_time);
    }
    else
    {
        /* Nothing is to interrupt: the CPU polls the status, and may start
         * the RSP again as soon as it sees it halted. What the program left
         * there is what it reads, from now on. */
        polled = 1;
    }
    if ((sp->regs[SP_STATUS_REG] & (SP_STATUS_HALT | SP_STATUS_BROKE)))
    {
        if (l_rsp_env.zb_end_set && !l_zb_shadow_armed
            && sp->mem[0xfc0/4] == 1
            && l_zb_fresh_n == l_rsp_env.zb_end)
        {
            extern int angrylion_zboss_shadow(unsigned char *rdram,
                                              unsigned int rdram_size,
                                              unsigned char *dmem);
            angrylion_zboss_shadow((unsigned char*)sp->ri->rdram->dram,
                                   0x800000u,
                                   (unsigned char*)sp->mem);
        }
        l_zb_shadow_armed = 1;
    }

    if (!polled)
        sp->regs[SP_STATUS_REG] &=
            ~(SP_STATUS_TASKDONE | SP_STATUS_BROKE | SP_STATUS_HALT);
    if (polled || sp->rsp_task_locked)
        sp->regs[SP_STATUS_REG] |= broke;
}

void rsp_interrupt_event(void* opaque)
{
    struct rsp_core* sp = (struct rsp_core*)opaque;

    if (sp->rsp_task_locked)
    {
        /* An incomplete (streaming) task is still in flight. The real
         * RSP keeps executing on its own; the HLE equivalent only runs
         * when dispatched, and a CPU that has finished feeding the
         * stream just sleeps on the task-done interrupt without ever
         * writing SP_STATUS again -- so without a self-sustaining
         * pump the task would never be serviced again and the system
         * would deadlock. Re-dispatch it from here: each incomplete
         * return schedules another SP_INT, so the task keeps getting
         * time slices until it completes for real. */
        do_SP_Task(sp);
        return;
    }

    if (!sp->rsp_task_locked)
    {
        sp->regs[SP_STATUS_REG] |=
            SP_STATUS_TASKDONE | SP_STATUS_BROKE | SP_STATUS_HALT;
    }

    if ((sp->regs[SP_STATUS_REG] & SP_STATUS_INTR_BREAK) != 0)
    {
        raise_rcp_interrupt(sp->mi, MI_INTR_SP);
    }
}

void rsp_end_of_dma_event(void* opaque)
{
    struct rsp_core* sp = (struct rsp_core*)opaque;
    fifo_pop(sp);
}
