/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - savestates.c                                            *
 *   Mupen64Plus homepage: http://code.google.com/p/mupen64plus/           *
 *   Copyright (C) 2012 CasualJames                                        *
 *   Copyright (C) 2009 Olejl Tillin9                                      *
 *   Copyright (C) 2008 Richard42 Tillin9                                  *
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

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../api/m64p_types.h"
#include "../api/callbacks.h"
#include "../api/m64p_config.h"
#include "../api/core_config.h"
#include "../backends/libretro_clock.h"

#include "savestates.h"
#include "../device/device.h"
#include "main.h"
#include "rom.h"
#include "util.h"

#include "../device/rcp/ai/ai_controller.h"
#include "../device/memory/m64p_memory.h"
#include "../device/r4300/cp0.h"
#include "../device/r4300/cp1.h"
#include "../device/r4300/cp2.h"
#include "../device/rcp/pi/pi_controller.h"
#include "../plugin/plugin.h"
#include "../plugin/rsp_regs.h"
#include "../../../mupen64plus-rsp-hle/src/hle_state.h"
#include "../../../mupen64plus-video-angrylion/n64video_state.h"
#include "../device/r4300/r4300_core.h"
#include "../device/rcp/rdp/rdp_core.h"
#include "../device/rcp/ri/ri_controller.h"
#include "../device/rcp/rsp/rsp_core.h"
#include "../device/rcp/si/si_controller.h"
#include "../device/rcp/vi/vi_controller.h"
#include "../device/cart/af_rtc.h"
#include "../device/pif/pif.h"
#include "../device/controllers/game_controller.h"
#include "../device/controllers/paks/transferpak.h"
#include "../device/gb/gb_cart.h"
#include "../device/gb/mbc3_rtc.h"
#include "../osal/preproc.h"

extern uint32_t RollbackRtcOnLoadState;

static const char* savestate_magic = "M64+SAVE";
static const uint32_t savestate_latest_version = 0x00010010;  /* 1.16 */

enum {
   SAVESTATE_HEADER_SIZE = 8 + 4 + 32,
   SAVESTATE_CLOCK_SIZE = 20,
   SAVESTATE_RSP_REGS_SIZE = (32 + 2) * 4 + (32 * 8 + 3 * 8 + 7) * 2,
   SAVESTATE_RDP_SIZE = RDP_STATE_WORDS * 4,
   SAVESTATE_HIDDEN_SIZE = RDP_HIDDEN_SIZE + RDP_IMAGES_WORDS * 4,
   SAVESTATE_COP0_HIGH_SIZE = 6 * 4,
   SAVESTATE_LUTS_SIZE = 2 * 0x100000 * 4,
   SAVESTATE_TLB_RUNS_SIZE = 4 + TLB_RUNS * 16,
   /* what a state is larger than its contents, for later versions: these
    * take what they add from here, and the size stays */
   SAVESTATE_RESERVE = 0x10000 - HLE_STATE_SIZE - SAVESTATE_RDP_SIZE
         - RDP_IMAGES_WORDS * 4 - SAVESTATE_COP0_HIGH_SIZE
};

/* COP0's 64-bit registers: the array of them all has the lower halves */
static const unsigned char savestate_wide_cop0[6] = {
   CP0_CONTEXT_REG, CP0_BADVADDR_REG, CP0_ENTRYHI_REG, CP0_EPC_REG, CP0_XCONTEXT_REG, CP0_ERROREPC_REG
};

static size_t savestates_m64p_payload_size(uint32_t version)
{
   /* Fixed part through 1.6, then the mouse accumulator, Flash RAM and
    * noise phase, COP0/COP2 latches, calendar, RSP registers, the HLE
    * plugin's tasks, the RDP, RDRAM's ninth bits and COP0's upper halves. */
   return 16789580 + 4 * INPUT_MOUSE_STATE_WORDS + 146 + 16 + SAVESTATE_CLOCK_SIZE
      + (version >= 0x0001000b ? SAVESTATE_RSP_REGS_SIZE : 0)
      + (version >= 0x0001000d ? HLE_STATE_SIZE : 0)
      + (version >= 0x0001000e ? SAVESTATE_RDP_SIZE : 0)
      + (version >= 0x0001000f ? SAVESTATE_HIDDEN_SIZE : 0)
      + (version >= 0x00010010 ? SAVESTATE_COP0_HIGH_SIZE : 0)
      - (version >= 0x0001000c ? SAVESTATE_LUTS_SIZE - SAVESTATE_TLB_RUNS_SIZE : 0)
      + (g_aleck64_enabled ? ALECK64_SDRAM_SIZE + 1 : 0)
      + (g_aleck64_e90 ? ALECK64_E90_VRAM_SIZE + ALECK64_E90_PAL_SIZE + 4 : 0);
}

size_t savestates_m64p_buffer_size(void)
{
   return savestates_m64p_payload_size(savestate_latest_version) + SAVESTATE_RESERVE;
}

#ifdef HAVE_THR_AL
void n64video_noise_save(uint32_t* out);
void n64video_noise_load(const uint32_t* in);
#endif

/* The RDP of the renderer that keeps one: angrylion's or ParaLLEl's. For
 * another, there is nothing in a state. */
static void savestates_save_rdp(struct rdp_saved_state *rdp, unsigned char *hidden, struct rdp_saved_images *images)
{
#ifdef HAVE_PARALLEL
   if (parallel_state_used()) {
      parallel_state_save(rdp, hidden, images);
      return;
   }
#endif
#ifdef HAVE_THR_AL
   n64video_state_save(rdp);
   n64video_hidden_save(hidden, images);
#else
   memset(rdp, 0, sizeof(*rdp));
   memset(hidden, 0, RDP_HIDDEN_SIZE);
   memset(images, 0, sizeof(*images));
#endif
}

/* NULL for what an older state does not have: the registers stay, and the
 * ninth bits are as where nothing was drawn */
static void savestates_load_rdp(const struct rdp_saved_state *rdp, const unsigned char *hidden, const struct rdp_saved_images *images)
{
#ifdef HAVE_PARALLEL
   if (parallel_state_used()) {
      parallel_state_load(rdp, hidden, images);
      return;
   }
#endif
#ifdef HAVE_THR_AL
   n64video_state_load(rdp);
   n64video_hidden_load(hidden, images);
#endif
}

/* RDRAM is about to be read, or replaced: by the CPU, and not by a GPU that
 * is still drawing into it as well */
static void savestates_finish_rdp(void)
{
#ifdef HAVE_PARALLEL
   parallel_state_finish();
#endif
}

#define GETARRAY(buff, type, count) \
    (to_little_endian_buffer(buff, sizeof(type),count), \
     buff += count*sizeof(type), \
     (type *)(buff-count*sizeof(type)))
#define COPYARRAY(dst, buff, type, count) \
    memcpy(dst, GETARRAY(buff, type, count), sizeof(type)*count)
#define GETDATA(buff, type) ((type)savestates_getdata(&(buff), sizeof(type)))

/* One little-endian scalar of 1 to 8 bytes, read bytewise: the state
 * buffer has no alignment for its fields. */
static uint64_t savestates_getdata(unsigned char **buff, size_t size)
{
   uint64_t v = 0;
   size_t i;
   for (i = size; i-- > 0;)
      v = (v << 8) | (*buff)[i];
   *buff += size;
   return v;
}

#define PUTARRAY(src, buff, type, count) \
    memcpy(buff, src, sizeof(type)*count); \
    to_little_endian_buffer(buff, sizeof(type), count); \
    buff += count*sizeof(type);

#define PUTDATA(buff, type, value) \
    do { type x = value; PUTARRAY(&x, buff, type, 1); } while(0)

#define SAVESTATES_PAGE   0x1000
#define SAVESTATES_PAGES  (RDRAM_MAX_SIZE / SAVESTATES_PAGE)

#ifndef MSB_FIRST
/* Copies the pages of src that differ from dst, and sets their bits in
 * changed when it is given. Returns how many pages differed. */
static size_t savestates_restore_pages(void *dst, const unsigned char *src,
      size_t size, uint8_t *changed)
{
   unsigned char *d = (unsigned char*)dst;
   size_t n         = 0;
   size_t off;

   for (off = 0; off < size; off += SAVESTATES_PAGE)
   {
      size_t len = size - off;
      if (len > SAVESTATES_PAGE)
         len = SAVESTATES_PAGE;
      if (memcmp(d + off, src + off, len))
      {
         memcpy(d + off, src + off, len);
         if (changed)
            changed[(off / SAVESTATES_PAGE) >> 3] |=
               (uint8_t)(1u << ((off / SAVESTATES_PAGE) & 7));
         n++;
      }
   }
   return n;
}
#endif

/* The part of [paddr, paddr + len) a TLB half maps, through its virtual
 * pages: the interpreters cache code by virtual page. */
static void savestates_invalidate_mapped(uint32_t paddr, size_t len,
      int valid, uint32_t start, uint32_t end, uint32_t phys)
{
   uint32_t size = end - start + 1;
   uint32_t lo, hi;

   if (!valid || start >= end)
      return;
   lo = paddr > phys ? paddr : phys;
   hi = paddr + len < phys + size ? paddr + (uint32_t)len : phys + size;
   if (lo < hi)
      invalidate_r4300_cached_code(&g_dev.r4300, start + (lo - phys), hi - lo);
}

/* The code cached from physical [paddr, paddr + len): through both
 * unmapped segments, as a DMA into it invalidates it, and through every
 * TLB page over it. */
static void savestates_invalidate_range(uint32_t paddr, size_t len)
{
   size_t i;

   invalidate_r4300_cached_code(&g_dev.r4300, R4300_KSEG0 + paddr, len);
   invalidate_r4300_cached_code(&g_dev.r4300, R4300_KSEG1 + paddr, len);
   for (i = 0; i < 32; i++)
   {
      const struct tlb_entry *e = &g_dev.r4300.cp0.tlb.entries[i];
      savestates_invalidate_mapped(paddr, len, e->v_even,
            e->start_even, e->end_even, e->phys_even);
      savestates_invalidate_mapped(paddr, len, e->v_odd,
            e->start_odd, e->end_odd, e->phys_odd);
   }
}

/* Invalidates the cached code a load made stale: only what came from
 * memory that changed, unless the TLB or the arcade SDRAM did. */
static void savestates_invalidate_code(const uint8_t *dram_changed,
      int sp_changed, int pif_changed, int all)
{
   size_t p = 0;

   if (all)
   {
      invalidate_r4300_cached_code(&g_dev.r4300, 0, 0);
      return;
   }

   while (p < SAVESTATES_PAGES)
   {
      size_t first;
      if (!(dram_changed[p >> 3] & (1u << (p & 7))))
      {
         p++;
         continue;
      }
      for (first = p; p < SAVESTATES_PAGES
            && (dram_changed[p >> 3] & (1u << (p & 7))); p++);
      savestates_invalidate_range((uint32_t)(first * SAVESTATES_PAGE),
            (p - first) * SAVESTATES_PAGE);
   }
   if (sp_changed)
      savestates_invalidate_range(UINT32_C(0x04000000), SP_MEM_SIZE);
   if (pif_changed)
      savestates_invalidate_range(UINT32_C(0x1fc00000), 0x800);
}

int savestates_load_m64p(const unsigned char *data, size_t size)
{
   char queue[1024];
   uint32_t version;
   int saved_calendar_active = 0;
   int64_t saved_calendar_sec = 0;
   uint16_t saved_af_rtc_control = 0;
   int i;
   uint32_t FCR31;
   uint32_t* cp0_regs = r4300_cp0_regs(&g_dev.r4300.cp0);
   unsigned char *curr = (unsigned char*)data; // < HACK
   uint8_t dram_changed[SAVESTATES_PAGES / 8];
   int sp_changed  = 1;
   int pif_changed = 1;
   int tlb_changed = 1;
   struct tlb_entry tlb_entries[32];

   if (!data || size < SAVESTATE_HEADER_SIZE)
      return 0;

   /* Read and check Mupen64Plus magic number. */
   if(strncmp((char *)curr, savestate_magic, 8)!=0)
      return 0;

   curr += 8;

   version = load_beu32(curr);
   curr += 4;

   /* any 1.x up to the version this build writes */
   if (version < 0x00010000 || version > savestate_latest_version)
      return 0;

   if (version >= 0x0001000a && size < savestates_m64p_payload_size(version))
      return 0;

   /* Identity check.  New states carry the "M64H"-prefixed header
    * identity written by open_rom; reject those only on a real mismatch
    * (a state from a different game or build).  States written before
    * the MD5 removal carry an MD5 of the image here, which can no
    * longer be verified without hashing the ROM, so they are accepted
    * as-is. */
   if(!memcmp((char *)curr, "M64H", 4) && memcmp((char *)curr, ROM_SETTINGS.MD5, 32))
      return 0;

   curr += 32;

   /* Parse savestate */
   g_dev.rdram.regs[0][RDRAM_CONFIG_REG] = GETDATA(curr, uint32_t);
   g_dev.rdram.regs[0][RDRAM_DEVICE_ID_REG] = GETDATA(curr, uint32_t);
   g_dev.rdram.regs[0][RDRAM_DELAY_REG] = GETDATA(curr, uint32_t);
   g_dev.rdram.regs[0][RDRAM_MODE_REG] = GETDATA(curr, uint32_t);
   g_dev.rdram.regs[0][RDRAM_REF_INTERVAL_REG] = GETDATA(curr, uint32_t);
   g_dev.rdram.regs[0][RDRAM_REF_ROW_REG] = GETDATA(curr, uint32_t);
   g_dev.rdram.regs[0][RDRAM_RAS_INTERVAL_REG] = GETDATA(curr, uint32_t);
   g_dev.rdram.regs[0][RDRAM_MIN_INTERVAL_REG] = GETDATA(curr, uint32_t);
   g_dev.rdram.regs[0][RDRAM_ADDR_SELECT_REG] = GETDATA(curr, uint32_t);
   g_dev.rdram.regs[0][RDRAM_DEVICE_MANUF_REG] = GETDATA(curr, uint32_t);

   curr += 4; /* Padding from old implementation */
   g_dev.mi.regs[MI_INIT_MODE_REG] = GETDATA(curr, uint32_t);
   curr += 4; // Duplicate MI init mode flags from old implementation
   g_dev.mi.regs[MI_VERSION_REG] = GETDATA(curr, uint32_t);
   g_dev.mi.regs[MI_INTR_REG] = GETDATA(curr, uint32_t);
   g_dev.mi.regs[MI_INTR_MASK_REG] = GETDATA(curr, uint32_t);
   curr += 4; /* Padding from old implementation. */
   curr += 8; // Duplicated MI intr flags and padding from old implementation

   g_dev.pi.regs[PI_DRAM_ADDR_REG] = GETDATA(curr, uint32_t);
   g_dev.pi.regs[PI_CART_ADDR_REG] = GETDATA(curr, uint32_t);
   g_dev.pi.regs[PI_RD_LEN_REG] = GETDATA(curr, uint32_t);
   g_dev.pi.regs[PI_WR_LEN_REG] = GETDATA(curr, uint32_t);
   g_dev.pi.regs[PI_STATUS_REG] = GETDATA(curr, uint32_t);
   g_dev.pi.regs[PI_BSD_DOM1_LAT_REG] = GETDATA(curr, uint32_t);
   g_dev.pi.regs[PI_BSD_DOM1_PWD_REG] = GETDATA(curr, uint32_t);
   g_dev.pi.regs[PI_BSD_DOM1_PGS_REG] = GETDATA(curr, uint32_t);
   g_dev.pi.regs[PI_BSD_DOM1_RLS_REG] = GETDATA(curr, uint32_t);
   g_dev.pi.regs[PI_BSD_DOM2_LAT_REG] = GETDATA(curr, uint32_t);
   g_dev.pi.regs[PI_BSD_DOM2_PWD_REG] = GETDATA(curr, uint32_t);
   g_dev.pi.regs[PI_BSD_DOM2_PGS_REG] = GETDATA(curr, uint32_t);
   g_dev.pi.regs[PI_BSD_DOM2_RLS_REG] = GETDATA(curr, uint32_t);

   g_dev.sp.regs[SP_MEM_ADDR_REG] = GETDATA(curr, uint32_t);
   g_dev.sp.regs[SP_DRAM_ADDR_REG] = GETDATA(curr, uint32_t);
   g_dev.sp.regs[SP_RD_LEN_REG] = GETDATA(curr, uint32_t);
   g_dev.sp.regs[SP_WR_LEN_REG] = GETDATA(curr, uint32_t);
   curr += 4; /* Padding from old implementation. */
   g_dev.sp.regs[SP_STATUS_REG] = GETDATA(curr, uint32_t);
   curr += 16; // Duplicated SP flags and padding from old implementation
   g_dev.sp.regs[SP_DMA_FULL_REG] = GETDATA(curr, uint32_t);
   g_dev.sp.regs[SP_DMA_BUSY_REG] = GETDATA(curr, uint32_t);
   g_dev.sp.regs[SP_SEMAPHORE_REG] = GETDATA(curr, uint32_t);

   g_dev.sp.regs2[SP_PC_REG] = GETDATA(curr, uint32_t);
   g_dev.sp.regs2[SP_IBIST_REG] = GETDATA(curr, uint32_t);

   g_dev.si.regs[SI_DRAM_ADDR_REG]      = GETDATA(curr, uint32_t);
   g_dev.si.regs[SI_PIF_ADDR_RD64B_REG] = GETDATA(curr, uint32_t);
   g_dev.si.regs[SI_PIF_ADDR_WR64B_REG] = GETDATA(curr, uint32_t);
   g_dev.si.regs[SI_STATUS_REG]         = GETDATA(curr, uint32_t);

   g_dev.vi.regs[VI_STATUS_REG] = GETDATA(curr, uint32_t);
   g_dev.vi.regs[VI_ORIGIN_REG] = GETDATA(curr, uint32_t) & UINT32_C(0xffffff);
   g_dev.vi.regs[VI_WIDTH_REG] = GETDATA(curr, uint32_t);
   g_dev.vi.regs[VI_V_INTR_REG] = GETDATA(curr, uint32_t);
   g_dev.vi.regs[VI_CURRENT_REG] = GETDATA(curr, uint32_t);
   g_dev.vi.regs[VI_BURST_REG] = GETDATA(curr, uint32_t);
   g_dev.vi.regs[VI_V_SYNC_REG] = GETDATA(curr, uint32_t);
   g_dev.vi.regs[VI_H_SYNC_REG] = GETDATA(curr, uint32_t);
   g_dev.vi.regs[VI_LEAP_REG] = GETDATA(curr, uint32_t);
   g_dev.vi.regs[VI_H_START_REG] = GETDATA(curr, uint32_t);
   g_dev.vi.regs[VI_V_START_REG] = GETDATA(curr, uint32_t);
   g_dev.vi.regs[VI_V_BURST_REG] = GETDATA(curr, uint32_t);
   g_dev.vi.regs[VI_X_SCALE_REG] = GETDATA(curr, uint32_t);
   g_dev.vi.regs[VI_Y_SCALE_REG] = GETDATA(curr, uint32_t);
   g_dev.vi.delay = GETDATA(curr, unsigned int);

   gfx.viStatusChanged();
   gfx.viWidthChanged();

   g_dev.ri.regs[RI_MODE_REG]         = GETDATA(curr, uint32_t);
   g_dev.ri.regs[RI_CONFIG_REG]       = GETDATA(curr, uint32_t);
   g_dev.ri.regs[RI_CURRENT_LOAD_REG] = GETDATA(curr, uint32_t);
   g_dev.ri.regs[RI_SELECT_REG]       = GETDATA(curr, uint32_t);
   g_dev.ri.regs[RI_REFRESH_REG]      = GETDATA(curr, uint32_t);
   g_dev.ri.regs[RI_LATENCY_REG]      = GETDATA(curr, uint32_t);
   g_dev.ri.regs[RI_ERROR_REG]        = GETDATA(curr, uint32_t);
   g_dev.ri.regs[RI_WERROR_REG]       = GETDATA(curr, uint32_t);

   g_dev.ai.regs[AI_DRAM_ADDR_REG] = GETDATA(curr, uint32_t);
   g_dev.ai.regs[AI_LEN_REG] = GETDATA(curr, uint32_t);
   g_dev.ai.regs[AI_CONTROL_REG] = GETDATA(curr, uint32_t);
   g_dev.ai.regs[AI_STATUS_REG] = GETDATA(curr, uint32_t);
   g_dev.ai.regs[AI_DACRATE_REG] = GETDATA(curr, uint32_t);
   g_dev.ai.regs[AI_BITRATE_REG] = GETDATA(curr, uint32_t);
   g_dev.ai.fifo[1].duration     = GETDATA(curr, unsigned int);
   g_dev.ai.fifo[1].length       = GETDATA(curr, uint32_t);
   g_dev.ai.fifo[0].duration     = GETDATA(curr, unsigned int);
   g_dev.ai.fifo[0].length       = GETDATA(curr, uint32_t);
   g_dev.ai.last_read       = GETDATA(curr, uint32_t);
   /* (the count the DAC's silence was handed over up to is not this state's) */
   g_dev.ai.ai_idle_known   = 0;

   /* best effort initialization of fifo addresses...
    * You might get a small sound "pop" because address might be wrong.
    * Proper initialization requires changes to savestate format
    */
   g_dev.ai.fifo[0].address = g_dev.ai.regs[AI_DRAM_ADDR_REG];
   g_dev.ai.fifo[1].address = g_dev.ai.regs[AI_DRAM_ADDR_REG];
   g_dev.ai.samples_format_changed = 1;

   g_dev.dp.dpc_regs[DPC_START_REG] = GETDATA(curr, uint32_t);
   g_dev.dp.dpc_regs[DPC_END_REG]   = GETDATA(curr, uint32_t);
   g_dev.dp.dpc_regs[DPC_CURRENT_REG] = GETDATA(curr, uint32_t);
   /* Padding once, and only looked at with END_VALID, which was not set then */
   g_dev.dp.first_end = GETDATA(curr, uint32_t);
   g_dev.dp.dpc_regs[DPC_STATUS_REG] = GETDATA(curr, uint32_t);
   curr += 11; // Duplicated DPC status flag bytes from old implementation
   /* The final byte of the old 12-byte flag/padding block was always
    * written as zero; it now carries dp->do_on_unfreeze so that a DP
    * interrupt parked while DPC_STATUS_FREEZE is set (do_SP_Task defers
    * it to the game's CLR_FREEZE write) survives a savestate. States
    * from older cores hold zero here, which is the old load behavior.
    * Without this, a state captured inside the freeze window loses the
    * parked interrupt: the game's in-flight frame never retires and it
    * softlocks immediately on load (Blast Corps' logo cadence parks a
    * DP interrupt during most of every frame). */
   g_dev.dp.do_on_unfreeze = GETDATA(curr, uint8_t);
   g_dev.dp.dpc_regs[DPC_CLOCK_REG] = GETDATA(curr, uint32_t);
   g_dev.dp.dpc_regs[DPC_BUFBUSY_REG] = GETDATA(curr, uint32_t);
   g_dev.dp.dpc_regs[DPC_PIPEBUSY_REG] = GETDATA(curr, uint32_t);
   g_dev.dp.dpc_regs[DPC_TMEM_REG] = GETDATA(curr, uint32_t);

   g_dev.dp.dps_regs[DPS_TBIST_REG] = GETDATA(curr, uint32_t);
   g_dev.dp.dps_regs[DPS_TEST_MODE_REG] = GETDATA(curr, uint32_t);
   g_dev.dp.dps_regs[DPS_BUFTEST_ADDR_REG] = GETDATA(curr, uint32_t);
   g_dev.dp.dps_regs[DPS_BUFTEST_DATA_REG] = GETDATA(curr, uint32_t);

   savestates_finish_rdp();

   /* Run-ahead and rewind load a state every frame, nearly all of it
    * what is already there: copy only the pages that differ, so that
    * only the code cached from those has to be invalidated. */
#ifdef MSB_FIRST
   memset(dram_changed, 0xff, sizeof(dram_changed));
   COPYARRAY(g_dev.rdram.dram, curr, uint32_t, RDRAM_MAX_SIZE/4);
   COPYARRAY(g_dev.sp.mem, curr, uint32_t, SP_MEM_SIZE/4);
   COPYARRAY(g_dev.pif.ram, curr, uint8_t, PIF_RAM_SIZE);
#else
   memset(dram_changed, 0, sizeof(dram_changed));
   savestates_restore_pages(g_dev.rdram.dram, curr, RDRAM_MAX_SIZE, dram_changed);
   curr += RDRAM_MAX_SIZE;
   sp_changed  = savestates_restore_pages(g_dev.sp.mem, curr, SP_MEM_SIZE, NULL) != 0;
   curr += SP_MEM_SIZE;
   pif_changed = savestates_restore_pages(g_dev.pif.ram, curr, PIF_RAM_SIZE, NULL) != 0;
   curr += PIF_RAM_SIZE;
#endif
   /* The joybus channel layout (each channel's tx/rx pointers into PIF RAM)
    * is derived state set up when the game writes a command block with the
    * format flag, and is not part of the savestate. Games that format the
    * block once and then poll it with read DMAs only (Doom 64) lose all
    * controller input when a state is loaded into a session whose channels
    * do not happen to match -- the resident command block is in the saved
    * PIF RAM, but no format write ever recurs to rebuild the channels.
    * Re-derive them from the restored PIF RAM. */
   setup_channels_format(&g_dev.pif);

   /* extra rsp handshake state (since 1.2) - companion to the
    * parallel-rsp accuracy backport; upstream mupen64plus-core#1153
    * persists rsp_status/first_run/rsp_wait, whose fork-equivalent
    * here is the rsp_task_locked flag. Pre-1.2 states predate this
    * field; like the 1.4 RSP DMA FIFO block below, give them the
    * power-on default (0, unlocked) rather than leaving whatever was
    * live before the load. A stale rsp_task_locked == 1 makes
    * rsp_core's run gating treat a task as perpetually held against
    * the restored SP_STATUS/event queue, so the CPU spins waiting on
    * an SP interrupt that never arrives -- the emulated machine makes
    * no forward progress (one frame, then a hang) on load. */
   if (version >= 0x00010002)
      g_dev.sp.rsp_task_locked = GETDATA(curr, uint32_t);
   else
      g_dev.sp.rsp_task_locked = 0;

   g_dev.cart.use_flashram = GETDATA(curr, int);
   g_dev.cart.flashram.mode = GETDATA(curr, int);
   g_dev.cart.flashram.status = GETDATA(curr, unsigned long long);

   if (version < 0x0001000c) {
#ifdef MSB_FIRST
      COPYARRAY(g_dev.r4300.cp0.tlb.LUT_r, curr, unsigned int, 0x100000);
      COPYARRAY(g_dev.r4300.cp0.tlb.LUT_w, curr, unsigned int, 0x100000);
#else
      tlb_changed  = savestates_restore_pages(g_dev.r4300.cp0.tlb.LUT_r, curr,
            0x100000 * sizeof(unsigned int), NULL) != 0;
      curr += 0x100000 * sizeof(unsigned int);
      tlb_changed |= savestates_restore_pages(g_dev.r4300.cp0.tlb.LUT_w, curr,
            0x100000 * sizeof(unsigned int), NULL) != 0;
      curr += 0x100000 * sizeof(unsigned int);
#endif
   }

   *r4300_llbit(&g_dev.r4300) = GETDATA(curr, unsigned int);
   COPYARRAY(r4300_regs(&g_dev.r4300), curr, int64_t, 32);
   COPYARRAY(cp0_regs, curr, uint32_t, 32);
   set_fpr_pointers(&g_dev.r4300.cp1, cp0_regs[CP0_STATUS_REG]);
   *r4300_mult_lo(&g_dev.r4300) = GETDATA(curr, int64_t);
   *r4300_mult_hi(&g_dev.r4300) = GETDATA(curr, int64_t);
   COPYARRAY(r4300_cp1_regs(&g_dev.r4300.cp1), curr, int64_t, 32);

   /* 32-bit FPR mode requires data shuffling because 
    * 64-bit layout is always stored in savestate file */
   if ((cp0_regs[CP0_STATUS_REG] & UINT32_C(0x04000000)) == 0)  
      set_fpr_pointers(&g_dev.r4300.cp1, cp0_regs[CP0_STATUS_REG]);
   *r4300_cp1_fcr0(&g_dev.r4300.cp1) = GETDATA(curr, uint32_t);
   FCR31 = GETDATA(curr, uint32_t);
   *r4300_cp1_fcr31(&g_dev.r4300.cp1) = FCR31;
   update_x86_rounding_mode(&g_dev.r4300.cp1);

   for (i = 0; i < 32; i++)
   {
      /* (with the padding of the one there, to compare them) */
      tlb_entries[i]            = g_dev.r4300.cp0.tlb.entries[i];
      tlb_entries[i].mask       = GETDATA(curr, short);
      curr += 2;

      tlb_entries[i].vpn2       = GETDATA(curr, unsigned int);
      tlb_entries[i].g          = GETDATA(curr, char);
      tlb_entries[i].asid       = GETDATA(curr, unsigned char);
      curr += 2;

      tlb_entries[i].pfn_even   = GETDATA(curr, unsigned int);
      tlb_entries[i].c_even     = GETDATA(curr, char);
      tlb_entries[i].d_even     = GETDATA(curr, char);
      tlb_entries[i].v_even     = GETDATA(curr, char);
      curr++;

      tlb_entries[i].pfn_odd    = GETDATA(curr, unsigned int);
      tlb_entries[i].c_odd      = GETDATA(curr, char);
      tlb_entries[i].d_odd      = GETDATA(curr, char);
      tlb_entries[i].v_odd      = GETDATA(curr, char);
      tlb_entries[i].r          = GETDATA(curr, char);

      tlb_entries[i].start_even = GETDATA(curr, unsigned int);
      tlb_entries[i].end_even   = GETDATA(curr, unsigned int);
      tlb_entries[i].phys_even  = GETDATA(curr, unsigned int);
      tlb_entries[i].start_odd  = GETDATA(curr, unsigned int);
      tlb_entries[i].end_odd    = GETDATA(curr, unsigned int);
      tlb_entries[i].phys_odd   = GETDATA(curr, unsigned int);

      /* Bits 31:13 of the address only, before 1.16: those above are its sign */
      if (version < 0x00010010) {
         const int negative  = (tlb_entries[i].vpn2 & 0x40000) != 0;
         tlb_entries[i].vpn2 = (tlb_entries[i].vpn2 & 0x7ffff) | (negative ? 0x7f80000 : 0);
         tlb_entries[i].r    = negative ? 3 : 0;
      }
   }

   /* The TLB's LUTs, 8 MiB of them before 1.12: only touched if they or
    * the entries differ */
   if (version >= 0x0001000c) {
      static struct tlb_run runs[TLB_RUNS], now[TLB_RUNS];
      const unsigned char tlb_asid = (unsigned char)r4300_cp0_regs(&g_dev.r4300.cp0)[CP0_ENTRYHI_REG];
      uint32_t count = GETDATA(curr, uint32_t);
      uint32_t live  = tlb_save_luts(&g_dev.r4300.cp0.tlb, now);
      COPYARRAY(runs, curr, uint32_t, TLB_RUNS * 4);
      tlb_changed = count != live
            || (count <= TLB_RUNS && memcmp(runs, now, count * sizeof(runs[0])))
            || tlb_asid != g_dev.r4300.cp0.tlb.asid
            || memcmp(tlb_entries, g_dev.r4300.cp0.tlb.entries, sizeof(tlb_entries));
      if (tlb_changed)
         tlb_load_luts(&g_dev.r4300.cp0.tlb, tlb_entries, tlb_asid, runs, count);
   }
   else {
      memcpy(g_dev.r4300.cp0.tlb.entries, tlb_entries, sizeof(tlb_entries));
      g_dev.r4300.cp0.tlb.asid = (unsigned char)r4300_cp0_regs(&g_dev.r4300.cp0)[CP0_ENTRYHI_REG];
   }

   savestates_invalidate_code(dram_changed, sp_changed, pif_changed,
         tlb_changed || g_aleck64_enabled);
   savestates_load_set_pc(&g_dev.r4300, GETDATA(curr, uint32_t));

   *r4300_cp0_next_interrupt(&g_dev.r4300.cp0) = GETDATA(curr, unsigned int);
   g_dev.vi.delay  = GETDATA(curr, unsigned int);
   g_dev.vi.field    = GETDATA(curr, unsigned int);

   memcpy(queue, curr, sizeof(queue));
   to_little_endian_buffer(queue, 4, 256);
   load_eventqueue_infos(&g_dev.r4300.cp0, queue);
   curr += sizeof(queue);

   *r4300_cp0_last_addr(&g_dev.r4300.cp0) = *r4300_pc(&g_dev.r4300);
   
   /* The calendar block later in the state determines whether to restore
    * this control word independently of the host rollback option. */
   if (version >= 0x00010001) {
      struct tm timestamp;
      COPYARRAY(&timestamp, curr, int, 9);
      saved_af_rtc_control = (uint16_t)timestamp.tm_year;
   }

   /* Transfer Pak / GB cart volatile state (since 1.3); see the matching
    * block in savestates_save_m64p for the rationale and layout.  Older
    * states simply lack this block, so the GB cart keeps the state it was
    * initialised with at load_game time (the prior behaviour). */
   if (version >= 0x00010003) {
      for (i = 0; i < GAME_CONTROLLERS_COUNT; ++i)
      {
         struct transferpak* tpk = &g_dev.transferpaks[i];
         struct gb_cart* gb = tpk->gb_cart;
         int j;

         tpk->enabled             = GETDATA(curr, uint32_t);
         tpk->bank                = GETDATA(curr, uint32_t);
         tpk->access_mode         = GETDATA(curr, uint32_t);
         tpk->access_mode_changed = GETDATA(curr, uint32_t);

         /* Mirror the save side: the block is always present and fixed-size,
          * but gb_cart is NULL when no transferpak/GB cart is inserted. Read
          * and discard the bytes in that case rather than dereferencing NULL. */
         if (gb != NULL)
         {
            struct mbc3_rtc* rtc = &gb->rtc;

            gb->rom_bank = GETDATA(curr, uint32_t);
            gb->ram_bank = GETDATA(curr, uint32_t);
            (void)GETDATA(curr, uint32_t); /* has_rtc dropped (next gb_cart) */

            for (j = 0; j < MBC3_RTC_REGS_COUNT; ++j)
               rtc->regs[j] = GETDATA(curr, uint8_t);
            for (j = 0; j < MBC3_RTC_REGS_COUNT; ++j)
               rtc->latched_regs[j] = GETDATA(curr, uint8_t);
            rtc->latch = GETDATA(curr, uint32_t);
            rtc->last_time = GETDATA(curr, int64_t);
         }
         else
         {
            (void)GETDATA(curr, uint32_t); /* rom_bank */
            (void)GETDATA(curr, uint32_t); /* ram_bank */
            (void)GETDATA(curr, uint32_t); /* has_rtc */

            for (j = 0; j < MBC3_RTC_REGS_COUNT; ++j)
               (void)GETDATA(curr, uint8_t); /* rtc regs */
            for (j = 0; j < MBC3_RTC_REGS_COUNT; ++j)
               (void)GETDATA(curr, uint8_t); /* rtc latched_regs */
            (void)GETDATA(curr, uint32_t); /* rtc latch */
            (void)GETDATA(curr, int64_t);  /* rtc last_time */
         }
      }
   }

   /* RSP DMA FIFO state (since 1.4). The SP_DMA_BUSY/FULL register bits and
    * any pending RSP_DMA_EVT are already restored (via the SP register block
    * and the event queue respectively); this restores the two FIFO transfer
    * descriptors so a state saved with a DMA still queued resumes correctly.
    * Older states lack this block: the FIFO is left zeroed (its power-on
    * state), which is correct because pre-1.4 builds executed SP DMA
    * synchronously and never had an in-flight transfer at a save point. */
   if (version >= 0x00010004) {
      int k;
      for (k = 0; k < SP_DMA_FIFO_SIZE; ++k)
      {
         g_dev.sp.fifo[k].dir      = GETDATA(curr, uint32_t);
         g_dev.sp.fifo[k].length   = GETDATA(curr, uint32_t);
         g_dev.sp.fifo[k].memaddr  = GETDATA(curr, uint32_t);
         g_dev.sp.fifo[k].dramaddr = GETDATA(curr, uint32_t);
      }
   }

   /* Aleck64 arcade board state (since 1.5); see the matching save block.
    * Pre-1.5 states of an Aleck64 game lack it: SDRAM keeps its current
    * contents, which is no worse than the pre-1.5 behaviour. */
   if (version >= 0x00010005 && g_aleck64_enabled) {
      COPYARRAY(g_dev.aleck64.sdram, curr, uint32_t, ALECK64_SDRAM_SIZE/4);
      g_dev.aleck64.mahjong_row = GETDATA(curr, uint8_t);
   }

   /* E90 sprite overlay state (since 1.6); only that board carries the chip */
   if (version >= 0x00010006 && g_aleck64_e90) {
      COPYARRAY(g_dev.aleck64.e90_vram, curr, uint32_t, ALECK64_E90_VRAM_SIZE/4);
      COPYARRAY(g_dev.aleck64.e90_pal, curr, uint32_t, ALECK64_E90_PAL_SIZE/4);
      g_dev.aleck64.e90_enable = GETDATA(curr, uint32_t);
   }

   /* Mouse-to-stick accumulator (since 1.7); older states start it clear */
   if (version >= 0x00010007) {
      int32_t ms[INPUT_MOUSE_STATE_WORDS];
      COPYARRAY(ms, curr, int32_t, INPUT_MOUSE_STATE_WORDS);
      inputMouseStateLoad(ms);
   }
   else
      inputMouseStateLoad(NULL);

   /* Flash RAM command state and the angrylion noise phase (since 1.8).
    * Before, a state saved between a flash page load and its program
    * command lost the page buffer and erase offset, and the noise phase
    * restarted, so dithered frames after a load differed from the ones
    * the uninterrupted run drew. */
   if (version >= 0x00010008) {
      uint32_t noise[2];
      COPYARRAY(g_dev.cart.flashram.page_buf, curr, uint8_t, 128);
      COPYARRAY(g_dev.cart.flashram.silicon_id, curr, uint32_t, 2);
      g_dev.cart.flashram.erase_page = GETDATA(curr, uint16_t);
      COPYARRAY(noise, curr, uint32_t, 2);
#ifdef HAVE_THR_AL
      n64video_noise_load(noise);
#endif
   }

   /* COP0 and COP2 move latches (since 1.9): an MFC0 of an unused register
    * and the COP2 moves read back the last value moved in. Older states
    * clear them, as at power-on. */
   if (version >= 0x00010009) {
      *r4300_cp0_latch(&g_dev.r4300.cp0) = GETDATA(curr, uint64_t);
      *r4300_cp2_latch(&g_dev.r4300.cp2) = GETDATA(curr, uint64_t);
   }
   else {
      *r4300_cp0_latch(&g_dev.r4300.cp0) = 0;
      *r4300_cp2_latch(&g_dev.r4300.cp2) = 0;
   }

   if (version >= 0x0001000a) {
      int32_t utc_offset;
      uint32_t phase;
      saved_calendar_active = GETDATA(curr, uint32_t) != 0;
      saved_calendar_sec = GETDATA(curr, int64_t);
      utc_offset = GETDATA(curr, int32_t);
      phase = GETDATA(curr, uint32_t);
      if (saved_calendar_active && g_clock_libretro.active)
         clock_libretro_restore(&g_clock_libretro, saved_calendar_sec, utc_offset, phase);
   }

   /* The RSP's registers (since 1.11), for a task that is paused. An older
    * state has none, and those there are stay. */
   if (version >= 0x0001000b) {
      struct rsp_regs regs;
      COPYARRAY(regs.sr, curr, uint32_t, 32);
      regs.branch_target = GETDATA(curr, uint32_t);
      regs.status_polls  = GETDATA(curr, uint32_t);
      COPYARRAY(regs.vr[0], curr, uint16_t, 32 * 8);
      COPYARRAY(regs.acc[0], curr, uint16_t, 3 * 8);
      regs.vco           = GETDATA(curr, uint16_t);
      regs.vcc           = GETDATA(curr, uint16_t);
      regs.vce           = GETDATA(curr, uint16_t);
      regs.div_in        = GETDATA(curr, uint16_t);
      regs.div_out       = GETDATA(curr, uint16_t);
      regs.div_double    = GETDATA(curr, uint16_t);
      regs.delay_slot    = GETDATA(curr, uint16_t);
      if (regs.status_polls == 0 || regs.status_polls > RSP_REGS_POLLS)
         regs.status_polls = RSP_REGS_POLLS;
      plugin_rsp_load_regs(&regs);
   }

   /* The HLE plugin's tasks (since 1.13) */
   if (version >= 0x0001000d) {
      hleLoadState(curr, HLE_STATE_SIZE);
      curr += HLE_STATE_SIZE;
   }
   else
      hleLoadState(NULL, 0);

   /* The RDP (since 1.14), and RDRAM's ninth bits and the images in it
    * (since 1.15) */
   {
      struct rdp_saved_state rdp;       /* all of it is 32-bit words */
      struct rdp_saved_images images;
      const unsigned char *hidden = NULL;
      if (version >= 0x0001000e)
         COPYARRAY(&rdp, curr, uint32_t, RDP_STATE_WORDS);
      if (version >= 0x0001000f) {
         hidden = curr;
         curr += RDP_HIDDEN_SIZE;
         COPYARRAY(&images, curr, uint32_t, RDP_IMAGES_WORDS);
      }
      savestates_load_rdp(version >= 0x0001000e ? &rdp : NULL, hidden, hidden ? &images : NULL);

      /* COP0's upper halves (since 1.16) */
      if (version >= 0x00010010) {
         for (i = 0; i < 6; i++)
            g_dev.r4300.cp0.regs_high[savestate_wide_cop0[i]] = GETDATA(curr, uint32_t);
      }
      else
         cp0_extend_wide_registers(&g_dev.r4300.cp0);
#ifdef HAVE_THR_AL
      if (version >= 0x0001000f && size >= (size_t)(curr - data) + RDP_COMBINED_WORDS * 4) {
         uint32_t combined[RDP_COMBINED_WORDS];
         COPYARRAY(combined, curr, uint32_t, RDP_COMBINED_WORDS);
         n64video_combined_load(combined);
      }
#endif
   }

   if (version >= 0x00010001
         && (g_clock_libretro.active ? saved_calendar_active : RollbackRtcOnLoadState))
      g_dev.cart.af_rtc.control = saved_af_rtc_control;

   /* Rebase the MBC3's lazy update without changing its registers or latch.
    * Only a saved frontend clock tells us how much time was still pending. */
   if (version >= 0x00010003 && saved_calendar_active != (g_clock_libretro.active != 0)) {
      for (i = 0; i < GAME_CONTROLLERS_COUNT; ++i) {
         struct gb_cart* gb = g_dev.transferpaks[i].gb_cart;
         if (gb != NULL && gb->rtc.iclock != NULL) {
            struct mbc3_rtc* rtc = &gb->rtc;
            int64_t now = rtc->iclock->get_time(rtc->clock);
            int64_t last = rtc->last_time;
            rtc->last_time = now;
            if (saved_calendar_active && saved_calendar_sec > last) {
               uint64_t elapsed = (uint64_t)saved_calendar_sec - (uint64_t)last;
               if (elapsed <= INT64_MAX && now >= INT64_MIN + (int64_t)elapsed)
                  rtc->last_time = now - (int64_t)elapsed;
            }
         }
      }
   }

   rdp_restore_dpc_clock(&g_dev.dp);

   /* deliver callback to indicate 
    * completion of state loading operation */
   StateChanged(M64CORE_STATE_LOADCOMPLETE, 1);

   return 1;
}

int savestates_save_m64p(unsigned char *data, size_t size)
{
   unsigned char outbuf[4];
   int i, queuelength;
   char queue[1024];
   uint32_t* cp0_regs = r4300_cp0_regs(&g_dev.r4300.cp0);
   unsigned char *curr = (unsigned char*)data;

   if (!curr || size < savestates_m64p_payload_size(savestate_latest_version))
   {
      /* Deliver callback to indicate failure of state saving
       * operation; without this, listeners waiting for the
       * SAVECOMPLETE notification block forever when the
       * caller hands us a NULL or short buffer. Matches the upstream
       * mupen64plus-core fix for issue #1031. */
      StateChanged(M64CORE_STATE_SAVECOMPLETE, 0);
      return 0;
   }

   savestates_finish_rdp();

   queuelength = save_eventqueue_infos(&g_dev.r4300.cp0, queue);

   // Write the save state data to memory
   PUTARRAY(savestate_magic, curr, unsigned char, 8);

   outbuf[0] = (savestate_latest_version >> 24) & 0xff;
   outbuf[1] = (savestate_latest_version >> 16) & 0xff;
   outbuf[2] = (savestate_latest_version >>  8) & 0xff;
   outbuf[3] = (savestate_latest_version >>  0) & 0xff;
   PUTARRAY(outbuf, curr, unsigned char, 4);

   PUTARRAY(ROM_SETTINGS.MD5, curr, char, 32);

   PUTDATA(curr, uint32_t, g_dev.rdram.regs[0][RDRAM_CONFIG_REG]);
   PUTDATA(curr, uint32_t, g_dev.rdram.regs[0][RDRAM_DEVICE_ID_REG]);
   PUTDATA(curr, uint32_t, g_dev.rdram.regs[0][RDRAM_DELAY_REG]);
   PUTDATA(curr, uint32_t, g_dev.rdram.regs[0][RDRAM_MODE_REG]);
   PUTDATA(curr, uint32_t, g_dev.rdram.regs[0][RDRAM_REF_INTERVAL_REG]);
   PUTDATA(curr, uint32_t, g_dev.rdram.regs[0][RDRAM_REF_ROW_REG]);
   PUTDATA(curr, uint32_t, g_dev.rdram.regs[0][RDRAM_RAS_INTERVAL_REG]);
   PUTDATA(curr, uint32_t, g_dev.rdram.regs[0][RDRAM_MIN_INTERVAL_REG]);
   PUTDATA(curr, uint32_t, g_dev.rdram.regs[0][RDRAM_ADDR_SELECT_REG]);
   PUTDATA(curr, uint32_t, g_dev.rdram.regs[0][RDRAM_DEVICE_MANUF_REG]);

   PUTDATA(curr, uint32_t, 0);
   PUTDATA(curr, uint32_t, g_dev.mi.regs[MI_INIT_MODE_REG]);
   PUTDATA(curr, uint8_t, g_dev.mi.regs[MI_INIT_MODE_REG] & 0x7F);
   PUTDATA(curr, uint8_t, (g_dev.mi.regs[MI_INIT_MODE_REG] & 0x80) != 0);
   PUTDATA(curr, uint8_t, (g_dev.mi.regs[MI_INIT_MODE_REG] & 0x100) != 0);
   PUTDATA(curr, uint8_t, (g_dev.mi.regs[MI_INIT_MODE_REG] & 0x200) != 0);
   PUTDATA(curr, uint32_t, g_dev.mi.regs[MI_VERSION_REG]);
   PUTDATA(curr, uint32_t, g_dev.mi.regs[MI_INTR_REG]);
   PUTDATA(curr, uint32_t, g_dev.mi.regs[MI_INTR_MASK_REG]);
   PUTDATA(curr, uint32_t, 0); /* Padding from old implementation */
   PUTDATA(curr, uint8_t, (g_dev.mi.regs[MI_INTR_MASK_REG] & 0x1) != 0);
   PUTDATA(curr, uint8_t, (g_dev.mi.regs[MI_INTR_MASK_REG] & 0x2) != 0);
   PUTDATA(curr, uint8_t, (g_dev.mi.regs[MI_INTR_MASK_REG] & 0x4) != 0);
   PUTDATA(curr, uint8_t, (g_dev.mi.regs[MI_INTR_MASK_REG] & 0x8) != 0);
   PUTDATA(curr, uint8_t, (g_dev.mi.regs[MI_INTR_MASK_REG] & 0x10) != 0);
   PUTDATA(curr, uint8_t, (g_dev.mi.regs[MI_INTR_MASK_REG] & 0x20) != 0);
   PUTDATA(curr, uint16_t, 0); // Padding from old implementation

   PUTDATA(curr, uint32_t, g_dev.pi.regs[PI_DRAM_ADDR_REG]);
   PUTDATA(curr, uint32_t, g_dev.pi.regs[PI_CART_ADDR_REG]);
   PUTDATA(curr, uint32_t, g_dev.pi.regs[PI_RD_LEN_REG]);
   PUTDATA(curr, uint32_t, g_dev.pi.regs[PI_WR_LEN_REG]);
   PUTDATA(curr, uint32_t, g_dev.pi.regs[PI_STATUS_REG]);
   PUTDATA(curr, uint32_t, g_dev.pi.regs[PI_BSD_DOM1_LAT_REG]);
   PUTDATA(curr, uint32_t, g_dev.pi.regs[PI_BSD_DOM1_PWD_REG]);
   PUTDATA(curr, uint32_t, g_dev.pi.regs[PI_BSD_DOM1_PGS_REG]);
   PUTDATA(curr, uint32_t, g_dev.pi.regs[PI_BSD_DOM1_RLS_REG]);
   PUTDATA(curr, uint32_t, g_dev.pi.regs[PI_BSD_DOM1_LAT_REG]);
   PUTDATA(curr, uint32_t, g_dev.pi.regs[PI_BSD_DOM1_PWD_REG]);
   PUTDATA(curr, uint32_t, g_dev.pi.regs[PI_BSD_DOM1_PGS_REG]);
   PUTDATA(curr, uint32_t, g_dev.pi.regs[PI_BSD_DOM1_RLS_REG]);

   PUTDATA(curr, uint32_t, g_dev.sp.regs[SP_MEM_ADDR_REG]);
   PUTDATA(curr, uint32_t, g_dev.sp.regs[SP_DRAM_ADDR_REG]);
   PUTDATA(curr, uint32_t, g_dev.sp.regs[SP_RD_LEN_REG]);
   PUTDATA(curr, uint32_t, g_dev.sp.regs[SP_WR_LEN_REG]);
   PUTDATA(curr, uint32_t, 0); /* Padding from old implementation */
   PUTDATA(curr, uint32_t, g_dev.sp.regs[SP_STATUS_REG]);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x1) != 0);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x2) != 0);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x4) != 0);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x8) != 0);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x10) != 0);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x20) != 0);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x40) != 0);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x80) != 0);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x100) != 0);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x200) != 0);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x400) != 0);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x800) != 0);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x1000) != 0);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x2000) != 0);
   PUTDATA(curr, uint8_t, (g_dev.sp.regs[SP_STATUS_REG] & 0x4000) != 0);
   PUTDATA(curr, uint8_t, 0);
   PUTDATA(curr, uint32_t, g_dev.sp.regs[SP_DMA_FULL_REG]);
   PUTDATA(curr, uint32_t, g_dev.sp.regs[SP_DMA_BUSY_REG]);
   PUTDATA(curr, uint32_t, g_dev.sp.regs[SP_SEMAPHORE_REG]);

   PUTDATA(curr, uint32_t, g_dev.sp.regs2[SP_PC_REG]);
   PUTDATA(curr, uint32_t, g_dev.sp.regs2[SP_IBIST_REG]);

   PUTDATA(curr, uint32_t, g_dev.si.regs[SI_DRAM_ADDR_REG]);
   PUTDATA(curr, uint32_t, g_dev.si.regs[SI_PIF_ADDR_RD64B_REG]);
   PUTDATA(curr, uint32_t, g_dev.si.regs[SI_PIF_ADDR_WR64B_REG]);
   PUTDATA(curr, uint32_t, g_dev.si.regs[SI_STATUS_REG]);

   PUTDATA(curr, uint32_t, g_dev.vi.regs[VI_STATUS_REG]);
   PUTDATA(curr, uint32_t, g_dev.vi.regs[VI_ORIGIN_REG]);
   PUTDATA(curr, uint32_t, g_dev.vi.regs[VI_WIDTH_REG]);
   PUTDATA(curr, uint32_t, g_dev.vi.regs[VI_V_INTR_REG]);
   PUTDATA(curr, uint32_t, g_dev.vi.regs[VI_CURRENT_REG]);
   PUTDATA(curr, uint32_t, g_dev.vi.regs[VI_BURST_REG]);
   PUTDATA(curr, uint32_t, g_dev.vi.regs[VI_V_SYNC_REG]);
   PUTDATA(curr, uint32_t, g_dev.vi.regs[VI_H_SYNC_REG]);
   PUTDATA(curr, uint32_t, g_dev.vi.regs[VI_LEAP_REG]);
   PUTDATA(curr, uint32_t, g_dev.vi.regs[VI_H_START_REG]);
   PUTDATA(curr, uint32_t, g_dev.vi.regs[VI_V_START_REG]);
   PUTDATA(curr, uint32_t, g_dev.vi.regs[VI_V_BURST_REG]);
   PUTDATA(curr, uint32_t, g_dev.vi.regs[VI_X_SCALE_REG]);
   PUTDATA(curr, uint32_t, g_dev.vi.regs[VI_Y_SCALE_REG]);
   PUTDATA(curr, unsigned int, g_dev.vi.delay);

   PUTDATA(curr, uint32_t, g_dev.ri.regs[RI_MODE_REG]);
   PUTDATA(curr, uint32_t, g_dev.ri.regs[RI_CONFIG_REG]);
   PUTDATA(curr, uint32_t, g_dev.ri.regs[RI_CURRENT_LOAD_REG]);
   PUTDATA(curr, uint32_t, g_dev.ri.regs[RI_SELECT_REG]);
   PUTDATA(curr, uint32_t, g_dev.ri.regs[RI_REFRESH_REG]);
   PUTDATA(curr, uint32_t, g_dev.ri.regs[RI_LATENCY_REG]);
   PUTDATA(curr, uint32_t, g_dev.ri.regs[RI_ERROR_REG]);
   PUTDATA(curr, uint32_t, g_dev.ri.regs[RI_WERROR_REG]);

   PUTDATA(curr, uint32_t, g_dev.ai.regs[AI_DRAM_ADDR_REG]);
   PUTDATA(curr, uint32_t, g_dev.ai.regs[AI_LEN_REG]);
   PUTDATA(curr, uint32_t, g_dev.ai.regs[AI_CONTROL_REG]);
   PUTDATA(curr, uint32_t, g_dev.ai.regs[AI_STATUS_REG]);
   PUTDATA(curr, uint32_t, g_dev.ai.regs[AI_DACRATE_REG]);
   PUTDATA(curr, uint32_t, g_dev.ai.regs[AI_BITRATE_REG]);
   PUTDATA(curr, unsigned int, g_dev.ai.fifo[1].duration);
   PUTDATA(curr, uint32_t, g_dev.ai.fifo[1].length);
   PUTDATA(curr, unsigned int, g_dev.ai.fifo[0].duration);
   PUTDATA(curr, uint32_t, g_dev.ai.fifo[0].length);
   PUTDATA(curr, uint32_t, g_dev.ai.last_read);

   PUTDATA(curr, uint32_t, g_dev.dp.dpc_regs[DPC_START_REG]);
   PUTDATA(curr, uint32_t, g_dev.dp.dpc_regs[DPC_END_REG]);
   PUTDATA(curr, uint32_t, g_dev.dp.dpc_regs[DPC_CURRENT_REG]);
   PUTDATA(curr, uint32_t, g_dev.dp.first_end);
   PUTDATA(curr, uint32_t, g_dev.dp.dpc_regs[DPC_STATUS_REG]);
   PUTDATA(curr, uint8_t, (g_dev.dp.dpc_regs[DPC_STATUS_REG] & 0x1) != 0);
   PUTDATA(curr, uint8_t, (g_dev.dp.dpc_regs[DPC_STATUS_REG] & 0x2) != 0);
   PUTDATA(curr, uint8_t, (g_dev.dp.dpc_regs[DPC_STATUS_REG] & 0x4) != 0);
   PUTDATA(curr, uint8_t, (g_dev.dp.dpc_regs[DPC_STATUS_REG] & 0x8) != 0);
   PUTDATA(curr, uint8_t, (g_dev.dp.dpc_regs[DPC_STATUS_REG] & 0x10) != 0);
   PUTDATA(curr, uint8_t, (g_dev.dp.dpc_regs[DPC_STATUS_REG] & 0x20) != 0);
   PUTDATA(curr, uint8_t, (g_dev.dp.dpc_regs[DPC_STATUS_REG] & 0x40) != 0);
   PUTDATA(curr, uint8_t, (g_dev.dp.dpc_regs[DPC_STATUS_REG] & 0x80) != 0);
   PUTDATA(curr, uint8_t, (g_dev.dp.dpc_regs[DPC_STATUS_REG] & 0x100) != 0);
   PUTDATA(curr, uint8_t, (g_dev.dp.dpc_regs[DPC_STATUS_REG] & 0x200) != 0);
   PUTDATA(curr, uint8_t, (g_dev.dp.dpc_regs[DPC_STATUS_REG] & 0x400) != 0);
   /* was always-zero padding; see the matching read above */
   PUTDATA(curr, uint8_t, g_dev.dp.do_on_unfreeze);
   rdp_sync_dpc_clock(&g_dev.dp);
   PUTDATA(curr, uint32_t, g_dev.dp.dpc_regs[DPC_CLOCK_REG]);
   PUTDATA(curr, uint32_t, g_dev.dp.dpc_regs[DPC_BUFBUSY_REG]);
   PUTDATA(curr, uint32_t, g_dev.dp.dpc_regs[DPC_PIPEBUSY_REG]);
   PUTDATA(curr, uint32_t, g_dev.dp.dpc_regs[DPC_TMEM_REG]);

   PUTDATA(curr, uint32_t, g_dev.dp.dps_regs[DPS_TBIST_REG]);
   PUTDATA(curr, uint32_t, g_dev.dp.dps_regs[DPS_TEST_MODE_REG]);
   PUTDATA(curr, uint32_t, g_dev.dp.dps_regs[DPS_BUFTEST_ADDR_REG]);
   PUTDATA(curr, uint32_t, g_dev.dp.dps_regs[DPS_BUFTEST_DATA_REG]);

   PUTARRAY(g_dev.rdram.dram, curr, uint32_t, RDRAM_MAX_SIZE/4);
   PUTARRAY(g_dev.sp.mem, curr, uint32_t, SP_MEM_SIZE/4);
   PUTARRAY(g_dev.pif.ram, curr, uint8_t, PIF_RAM_SIZE);

   /* extra rsp handshake state (since 1.2) - see savestates_load_m64p */
   PUTDATA(curr, uint32_t, g_dev.sp.rsp_task_locked);

   PUTDATA(curr, int, g_dev.cart.use_flashram);
   PUTDATA(curr, int, g_dev.cart.flashram.mode);
   PUTDATA(curr, unsigned long long, g_dev.cart.flashram.status);

   PUTDATA(curr, unsigned int, *r4300_llbit(&g_dev.r4300));
   PUTARRAY(r4300_regs(&g_dev.r4300), curr, int64_t, 32);
   PUTARRAY(cp0_regs, curr, uint32_t, 32);
   PUTDATA(curr, int64_t, *r4300_mult_lo(&g_dev.r4300));
   PUTDATA(curr, int64_t, *r4300_mult_hi(&g_dev.r4300));

   if ((cp0_regs[CP0_STATUS_REG] & UINT32_C(0x04000000)) == 0) // FR bit == 0 means 32-bit (MIPS I) FGR mode
      set_fpr_pointers(&g_dev.r4300.cp1, cp0_regs[CP0_STATUS_REG]);
   PUTARRAY(r4300_cp1_regs(&g_dev.r4300.cp1), curr, int64_t, 32);
   if ((cp0_regs[CP0_STATUS_REG] & UINT32_C(0x04000000)) == 0)
      set_fpr_pointers(&g_dev.r4300.cp1, cp0_regs[CP0_STATUS_REG]);  // put it back in 32-bit mode

   PUTDATA(curr, uint32_t, *r4300_cp1_fcr0(&g_dev.r4300.cp1));
   PUTDATA(curr, uint32_t, *r4300_cp1_fcr31(&g_dev.r4300.cp1));

   for (i = 0; i < 32; i++)
   {
      PUTDATA(curr, short, g_dev.r4300.cp0.tlb.entries[i].mask);
      PUTDATA(curr, short, 0);
      PUTDATA(curr, unsigned int, g_dev.r4300.cp0.tlb.entries[i].vpn2);
      PUTDATA(curr, char, g_dev.r4300.cp0.tlb.entries[i].g);
      PUTDATA(curr, unsigned char, g_dev.r4300.cp0.tlb.entries[i].asid);
      PUTDATA(curr, short, 0);
      PUTDATA(curr, unsigned int, g_dev.r4300.cp0.tlb.entries[i].pfn_even);
      PUTDATA(curr, char, g_dev.r4300.cp0.tlb.entries[i].c_even);
      PUTDATA(curr, char, g_dev.r4300.cp0.tlb.entries[i].d_even);
      PUTDATA(curr, char, g_dev.r4300.cp0.tlb.entries[i].v_even);
      PUTDATA(curr, char, 0);
      PUTDATA(curr, unsigned int, g_dev.r4300.cp0.tlb.entries[i].pfn_odd);
      PUTDATA(curr, char, g_dev.r4300.cp0.tlb.entries[i].c_odd);
      PUTDATA(curr, char, g_dev.r4300.cp0.tlb.entries[i].d_odd);
      PUTDATA(curr, char, g_dev.r4300.cp0.tlb.entries[i].v_odd);
      PUTDATA(curr, char, g_dev.r4300.cp0.tlb.entries[i].r);

      PUTDATA(curr, unsigned int, g_dev.r4300.cp0.tlb.entries[i].start_even);
      PUTDATA(curr, unsigned int, g_dev.r4300.cp0.tlb.entries[i].end_even);
      PUTDATA(curr, unsigned int, g_dev.r4300.cp0.tlb.entries[i].phys_even);
      PUTDATA(curr, unsigned int, g_dev.r4300.cp0.tlb.entries[i].start_odd);
      PUTDATA(curr, unsigned int, g_dev.r4300.cp0.tlb.entries[i].end_odd);
      PUTDATA(curr, unsigned int, g_dev.r4300.cp0.tlb.entries[i].phys_odd);
   }
   /* The TLB's LUTs (since 1.12) */
   {
      static struct tlb_run runs[TLB_RUNS];
      uint32_t count = tlb_save_luts(&g_dev.r4300.cp0.tlb, runs);
      size_t used    = (count > TLB_RUNS) ? 0 : count;
      memset(&runs[used], 0, (TLB_RUNS - used) * sizeof(runs[0]));
      PUTDATA(curr, uint32_t, count);
      PUTARRAY(runs, curr, uint32_t, TLB_RUNS * 4);
   }
   PUTDATA(curr, uint32_t, *r4300_pc(&g_dev.r4300));

   PUTDATA(curr, unsigned int, *r4300_cp0_next_interrupt(&g_dev.r4300.cp0));
   PUTDATA(curr, unsigned int, g_dev.vi.delay);
   PUTDATA(curr, unsigned int, g_dev.vi.field);

   to_little_endian_buffer(queue, 4, queuelength/4);
   PUTARRAY(queue, curr, char, queuelength);
   
   if( queuelength < sizeof(queue) ) {
      memset( curr, 0, sizeof(queue) - queuelength );
      curr += sizeof(queue) - queuelength;
   }

   struct tm af_rtc_tm; memset(&af_rtc_tm, 0, sizeof(af_rtc_tm));
   af_rtc_tm.tm_year = (int)g_dev.cart.af_rtc.control;
   PUTARRAY( &af_rtc_tm, curr, int, 9 );
   to_little_endian_buffer( (curr - 36), 4, 9 );

   /* Transfer Pak / GB cart volatile state (since 1.3).
    *
    * This persists the runtime state needed to keep a mid-play savestate
    * coherent for Transfer Pak titles: the pak access state, the GB cart
    * bank registers, and the MBC3 RTC (regs / latched regs / latch / last
    * update time).  GB cart *RAM* (battery save data) is intentionally NOT
    * stored here -- that belongs in the save-file path, not the savestate.
    *
    * The block is a fixed size (independent of whether a cart is inserted)
    * so the layout stays trivially seekable across versions. */
   for (i = 0; i < GAME_CONTROLLERS_COUNT; ++i)
   {
      struct transferpak* tpk = &g_dev.transferpaks[i];
      struct gb_cart* gb = tpk->gb_cart;
      int j;

      PUTDATA(curr, uint32_t, tpk->enabled);
      PUTDATA(curr, uint32_t, tpk->bank);
      PUTDATA(curr, uint32_t, tpk->access_mode);
      PUTDATA(curr, uint32_t, tpk->access_mode_changed);

      /* gb_cart is NULL unless a transferpak with a GB cartridge is inserted
       * (the common case is none). Write a zeroed, fixed-size block so the
       * layout stays seekable regardless; the matching load skips it the same
       * way. Dereferencing gb here crashed savestates for every game without a
       * transferpak. */
      if (gb != NULL)
      {
         struct mbc3_rtc* rtc = &gb->rtc;

         PUTDATA(curr, uint32_t, gb->rom_bank);
         PUTDATA(curr, uint32_t, gb->ram_bank);
         PUTDATA(curr, uint32_t, 0); /* has_rtc dropped (next gb_cart) */

         for (j = 0; j < MBC3_RTC_REGS_COUNT; ++j)
            PUTDATA(curr, uint8_t, rtc->regs[j]);
         for (j = 0; j < MBC3_RTC_REGS_COUNT; ++j)
            PUTDATA(curr, uint8_t, rtc->latched_regs[j]);
         PUTDATA(curr, uint32_t, rtc->latch);
         PUTDATA(curr, int64_t, (int64_t)rtc->last_time);
      }
      else
      {
         PUTDATA(curr, uint32_t, 0); /* rom_bank */
         PUTDATA(curr, uint32_t, 0); /* ram_bank */
         PUTDATA(curr, uint32_t, 0); /* has_rtc */

         for (j = 0; j < MBC3_RTC_REGS_COUNT; ++j)
            PUTDATA(curr, uint8_t, 0); /* rtc regs */
         for (j = 0; j < MBC3_RTC_REGS_COUNT; ++j)
            PUTDATA(curr, uint8_t, 0); /* rtc latched_regs */
         PUTDATA(curr, uint32_t, 0); /* rtc latch */
         PUTDATA(curr, int64_t, (int64_t)0); /* rtc last_time */
      }
   }

   /* RSP DMA FIFO state (since 1.4); see the matching load block. */
   {
      int k;
      for (k = 0; k < SP_DMA_FIFO_SIZE; ++k)
      {
         PUTDATA(curr, uint32_t, g_dev.sp.fifo[k].dir);
         PUTDATA(curr, uint32_t, g_dev.sp.fifo[k].length);
         PUTDATA(curr, uint32_t, g_dev.sp.fifo[k].memaddr);
         PUTDATA(curr, uint32_t, g_dev.sp.fifo[k].dramaddr);
      }
   }

   /* Aleck64 arcade board state (since 1.5). Only present when an Aleck64
    * romset is loaded: a state is only ever reloaded with the same content,
    * so presence at load time matches presence at save time. Dipswitches are
    * core options, not state. */
   if (g_aleck64_enabled) {
      PUTARRAY(g_dev.aleck64.sdram, curr, uint32_t, ALECK64_SDRAM_SIZE/4);
      PUTDATA(curr, uint8_t, g_dev.aleck64.mahjong_row);
   }

   /* E90 sprite overlay state (since 1.6) */
   if (g_aleck64_e90) {
      PUTARRAY(g_dev.aleck64.e90_vram, curr, uint32_t, ALECK64_E90_VRAM_SIZE/4);
      PUTARRAY(g_dev.aleck64.e90_pal, curr, uint32_t, ALECK64_E90_PAL_SIZE/4);
      PUTDATA(curr, uint32_t, g_dev.aleck64.e90_enable);
   }

   /* Mouse-to-stick accumulator (since 1.7): it decides what the game
    * reads, so rollback and run-ahead must restore it */
   {
      int32_t ms[INPUT_MOUSE_STATE_WORDS];
      inputMouseStateSave(ms);
      PUTARRAY(ms, curr, int32_t, INPUT_MOUSE_STATE_WORDS);
   }

   /* Flash RAM command state and the angrylion noise phase (since 1.8) */
   {
      uint32_t noise[2] = { 0, 0 };
#ifdef HAVE_THR_AL
      n64video_noise_save(noise);
#endif
      PUTARRAY(g_dev.cart.flashram.page_buf, curr, uint8_t, 128);
      PUTARRAY(g_dev.cart.flashram.silicon_id, curr, uint32_t, 2);
      PUTDATA(curr, uint16_t, g_dev.cart.flashram.erase_page);
      PUTARRAY(noise, curr, uint32_t, 2);
   }

   /* COP0 and COP2 move latches (since 1.9) */
   PUTDATA(curr, uint64_t, *r4300_cp0_latch(&g_dev.r4300.cp0));
   PUTDATA(curr, uint64_t, *r4300_cp2_latch(&g_dev.r4300.cp2));

   /* Frontend calendar (since 1.10). */
   PUTDATA(curr, uint32_t, g_clock_libretro.active);
   PUTDATA(curr, int64_t, g_clock_libretro.sec);
   PUTDATA(curr, int32_t, g_clock_libretro.utc_offset);
   PUTDATA(curr, uint32_t, g_clock_libretro.phase);

   /* The RSP's registers (since 1.11) */
   {
      struct rsp_regs regs;
      plugin_rsp_save_regs(&regs);
      PUTARRAY(regs.sr, curr, uint32_t, 32);
      PUTDATA(curr, uint32_t, regs.branch_target);
      PUTDATA(curr, uint32_t, regs.status_polls);
      PUTARRAY(regs.vr[0], curr, uint16_t, 32 * 8);
      PUTARRAY(regs.acc[0], curr, uint16_t, 3 * 8);
      PUTDATA(curr, uint16_t, regs.vco);
      PUTDATA(curr, uint16_t, regs.vcc);
      PUTDATA(curr, uint16_t, regs.vce);
      PUTDATA(curr, uint16_t, regs.div_in);
      PUTDATA(curr, uint16_t, regs.div_out);
      PUTDATA(curr, uint16_t, regs.div_double);
      PUTDATA(curr, uint16_t, regs.delay_slot);
   }

   /* The HLE plugin's tasks (since 1.13) */
   {
      size_t used = hleSaveState(curr, HLE_STATE_SIZE);
      memset(curr + used, 0, HLE_STATE_SIZE - used);
      curr += HLE_STATE_SIZE;
   }

   /* The RDP (since 1.14), and RDRAM's ninth bits and the images in it
    * (since 1.15) */
   {
      struct rdp_saved_state rdp;
      struct rdp_saved_images images;
      unsigned char *hidden = curr + RDP_STATE_WORDS * 4;
      savestates_save_rdp(&rdp, hidden, &images);
      PUTARRAY(&rdp, curr, uint32_t, RDP_STATE_WORDS);
      curr = hidden + RDP_HIDDEN_SIZE;
      PUTARRAY(&images, curr, uint32_t, RDP_IMAGES_WORDS);
   }

   /* COP0's upper halves (since 1.16) */
   for (i = 0; i < 6; i++)
      PUTDATA(curr, uint32_t, g_dev.r4300.cp0.regs_high[savestate_wide_cop0[i]]);

   /* The same machine is the same state, to its last byte. What follows is
    * in the reserve: a build that knows nothing of it does not read it. */
   {
      size_t used = curr - data;
      size_t end  = savestates_m64p_buffer_size();
      size_t left = (size < end ? size : end) - used;
      memset(curr, 0, left);
#ifdef HAVE_THR_AL
      if (left >= RDP_COMBINED_WORDS * 4) {
         uint32_t combined[RDP_COMBINED_WORDS];
         n64video_combined_save(combined);
         PUTARRAY(combined, curr, uint32_t, RDP_COMBINED_WORDS);
      }
#endif
   }

   /* Deliver callback to indicate completion
    * of state saving operation */
   StateChanged(M64CORE_STATE_SAVECOMPLETE, 1);

   return 1;
}

/* ---- libretro-fork savestate job/slot stubs -----------------------------
 * The RetroArch frontend manages save slots itself and drives save/load
 * through the buffer-based savestates_save_m64p/load_m64p above. next's
 * upstream job/slot scheduler (SDL-mutex based) is not used here; these
 * stubs satisfy frontend.c / CoreDoCommand without pulling in SDL. */
static unsigned int l_savestate_slot = 0;

savestates_job savestates_get_job(void) { return savestates_job_nothing; }
void savestates_set_job(savestates_job j, savestates_type t, const char *fn)
{ (void)j; (void)t; (void)fn; }
void savestates_select_slot(unsigned int s) { l_savestate_slot = s; }
unsigned int savestates_get_slot(void) { return l_savestate_slot; }
void savestates_inc_slot(void) { l_savestate_slot = (l_savestate_slot + 1) % 10; }
void savestates_set_autoinc_slot(int b) { (void)b; }
void savestates_init(void) { }
void savestates_deinit(void) { }
int  savestates_save(void) { return 0; }
int  savestates_load(void) { return 0; }
