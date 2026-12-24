/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-rsp-hle - plugin.c                                        *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2014 Bobby Smiles                                       *
 *   Copyright (C) 2009 Richard Goedeken                                   *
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

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "common.h"
#include "hle.h"
#include "hle_internal.h"
#include "hle_external.h"

#define M64P_PLUGIN_PROTOTYPES 1
#include "m64p_config.h"
#include "m64p_frontend.h"
#include "m64p_plugin.h"
#include "m64p_types.h"
#include "hle_state.h"

#define CONFIG_API_VERSION       0x020100
#define CONFIG_PARAM_VERSION     1.00

#define RSP_API_VERSION   0x20000
#define RSP_HLE_VERSION        0x020509
#define RSP_PLUGIN_API_VERSION 0x020000

/* local variables */
static struct hle_t g_hle;
static void (*l_CheckInterrupts)(void) = NULL;
static void (*l_ProcessDlistList)(void) = NULL;
static void (*l_ProcessAlistList)(void) = NULL;
static void (*l_ProcessRdpList)(void) = NULL;
static void (*l_ShowCFB)(void) = NULL;

#ifdef HAVE_LLE
/* LLE RSP fallback for tasks the HLE plugin does not recognize. The
 * cxd4 interpreter is statically linked into the libretro core, so
 * instead of dropping an unrecognized task on the floor -- silencing a
 * custom sound driver or starving a game of data it expects the ucode
 * to compute -- it can be executed accurately. */
extern void cxd4InitiateRSP(RSP_INFO Rsp_Info, unsigned int *CycleCount);
extern unsigned int cxd4DoRspCycles(unsigned int Cycles);

static int l_ForwardLleReady = 0;
#endif

/* Global functions needed by HLE core */
void HleVerboseMessage(void* UNUSED(user_defined), const char *message, ...)
{
}

void HleErrorMessage(void* UNUSED(user_defined), const char *message, ...)
{
}

void HleWarnMessage(void* UNUSED(user_defined), const char *message, ...)
{
}

void HleCheckInterrupts(void* UNUSED(user_defined))
{
    if (l_CheckInterrupts == NULL)
        return;

    (*l_CheckInterrupts)();
}

void HleProcessDlistList(void* UNUSED(user_defined))
{
    if (l_ProcessDlistList == NULL)
        return;

    (*l_ProcessDlistList)();
}

void HleProcessAlistList(void* UNUSED(user_defined))
{
    if (l_ProcessAlistList == NULL)
        return;

    (*l_ProcessAlistList)();
}

void HleProcessRdpList(void* UNUSED(user_defined))
{
    if (l_ProcessRdpList == NULL)
        return;

    (*l_ProcessRdpList)();
}

void HleShowCFB(void* UNUSED(user_defined))
{
    if (l_ShowCFB == NULL)
        return;

    (*l_ShowCFB)();
}

int HleForwardTask(void* user_defined)
{
#ifdef HAVE_LLE
    /* Execute the task on the statically linked cxd4 LLE RSP. Running
     * the interpreter to HALT performs the whole task, including its own
     * SP status signalling and MI interrupt raising, so the regular HLE
     * "unknown task" break must not run afterwards. */
    if (!l_ForwardLleReady)
        return -1;

    cxd4DoRspCycles(0xFFFFFFFF);
    return 0;
#else
    (void)user_defined;
    return -1;
#endif
}

/* DLL-exported functions */
EXPORT unsigned int CALL hleDoRspCycles(unsigned int Cycles)
{
    hle_execute(&g_hle);
    return Cycles;
}

EXPORT void CALL hleInitiateRSP(RSP_INFO Rsp_Info, unsigned int* CycleCount)
{
    hle_init(&g_hle,
             Rsp_Info.RDRAM,
             Rsp_Info.DMEM,
             Rsp_Info.IMEM,
             Rsp_Info.MI_INTR_REG,
             Rsp_Info.SP_MEM_ADDR_REG,
             Rsp_Info.SP_DRAM_ADDR_REG,
             Rsp_Info.SP_RD_LEN_REG,
             Rsp_Info.SP_WR_LEN_REG,
             Rsp_Info.SP_STATUS_REG,
             Rsp_Info.SP_DMA_FULL_REG,
             Rsp_Info.SP_DMA_BUSY_REG,
             Rsp_Info.SP_PC_REG,
             Rsp_Info.SP_SEMAPHORE_REG,
             Rsp_Info.DPC_START_REG,
             Rsp_Info.DPC_END_REG,
             Rsp_Info.DPC_CURRENT_REG,
             Rsp_Info.DPC_STATUS_REG,
             Rsp_Info.DPC_CLOCK_REG,
             Rsp_Info.DPC_BUFBUSY_REG,
             Rsp_Info.DPC_PIPEBUSY_REG,
             Rsp_Info.DPC_TMEM_REG,
             NULL);
    rdp_emit_hle_drop();

    l_CheckInterrupts = Rsp_Info.CheckInterrupts;
    l_ProcessDlistList = Rsp_Info.ProcessDlistList;
    l_ProcessAlistList = Rsp_Info.ProcessAlistList;
    l_ProcessRdpList = Rsp_Info.ProcessRdpList;
    l_ShowCFB = Rsp_Info.ShowCFB;

#ifdef HAVE_LLE
    /* cxd4 is started here, not by the first task it gets: a savestate may
     * be loaded into it before. It resets the SP program counter, which is
     * not its to reset. */
    {
        unsigned int saved_pc = *Rsp_Info.SP_PC_REG;
        cxd4InitiateRSP(Rsp_Info, NULL);
        *Rsp_Info.SP_PC_REG = saved_pc;
        l_ForwardLleReady = 1;
    }
#endif

    // Is the DoCommand really needed? It's upstream
    m64p_rom_header rom_header;
    CoreDoCommand(M64CMD_ROM_GET_HEADER, sizeof(rom_header), &rom_header);

    g_hle.hle_gfx = 1;
    g_hle.hle_aud = 0;
    
    /* notify fallback plugin */
    /*if (l_InitiateRSP) {
        l_InitiateRSP(Rsp_Info, CycleCount);
    }*/
}

EXPORT void CALL hleRomClosed(void)
{
     g_hle.cached_ucodes.count = 0;
     
    /* notify fallback plugin */
    /*if (l_RomClosed) {
        l_RomClosed();
    }*/
}

/* The audio tasks' DMEM is alist_buffer and mp3_buffer, not the RSP's own,
 * and like it is there for the next task. */
static void hle_state(RdpEmitState* st)
{
    struct alist_audio_t*  audio  = &g_hle.alist_audio;
    struct alist_naudio_t* naudio = &g_hle.alist_naudio;
    struct alist_nead_t*   nead   = &g_hle.alist_nead;

    /* (words of this host, as DMEM's are) */
    ST_WORDS(st, g_hle.alist_buffer);
    ST_WORDS(st, g_hle.mp3_buffer);

    ST_WORDS(st, audio->segments);
    ST_HALVES(st, audio->in);
    ST_HALVES(st, audio->out);
    ST_HALVES(st, audio->count);
    ST_HALVES(st, audio->dry_right);
    ST_HALVES(st, audio->wet_left);
    ST_HALVES(st, audio->wet_right);
    ST_HALVES(st, audio->dry);
    ST_HALVES(st, audio->wet);
    ST_HALVES(st, audio->vol);
    ST_HALVES(st, audio->target);
    ST_WORDS(st, audio->rate);
    ST_WORDS(st, audio->loop);
    ST_HALVES(st, audio->table);

    ST_HALVES(st, naudio->filter_spill);
    ST_BYTES(st, naudio->state_scratch);
    ST_HALVES(st, naudio->dry);
    ST_HALVES(st, naudio->wet);
    ST_HALVES(st, naudio->vol);
    ST_HALVES(st, naudio->target);
    ST_WORDS(st, naudio->rate);
    ST_WORDS(st, naudio->loop);
    ST_HALVES(st, naudio->table);

    ST_HALVES(st, nead->in);
    ST_HALVES(st, nead->out);
    ST_HALVES(st, nead->count);
    ST_HALVES(st, nead->env_values);
    ST_HALVES(st, nead->env_steps);
    ST_WORDS(st, nead->loop);
    ST_HALVES(st, nead->table);
    ST_HALVES(st, nead->filter_count);
    ST_HALVES(st, nead->filter_table);

    alist_state(st);
    alist_nead_state(st);
    hle_tasks_state(st);
}

size_t hleSaveState(unsigned char* state, size_t size)
{
    RdpEmitState st;
    size_t used;
    st.at   = state;
    st.end  = state + size;
    st.load = 0;
    hle_state(&st);
    used = (size_t)(st.at - state);
    return used + rdp_emit_hle_save(state + used, size - used);
}

void hleLoadState(const unsigned char* state, size_t size)
{
    RdpEmitState st;
    if (state == NULL)
    {
        hle_tasks_drop();
        rdp_emit_hle_drop();
        return;
    }
    st.at   = (unsigned char*)state;    /* (only read from) */
    st.end  = st.at + size;
    st.load = 1;
    hle_state(&st);
    rdp_emit_hle_load(st.at, (size_t)(st.end - st.at));
}
