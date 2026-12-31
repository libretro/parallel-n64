/* Rice's frame-buffer manager (mupen64plus-video-rice/src/FrameBuffer.c):
 *
 *   * random runs of colour images set (at a few addresses, the depth
 *     image's among them, of each size and width, with the commands after
 *     them in RDRAM) and drawn to, origins shown, frames and settings
 *     changed: every step's state held to what FrameBuffer.cpp did as C++;
 *   * at their edges: the depth image found drawn into as a texture, a
 *     CI found a frame buffer by the VI's origins, a CI's height;
 *   * whose texels are copied into RDRAM: an 8-bit palette image's, of a
 *     game that says it has such images. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Config.h"
#include "FrameBuffer.h"
#include "GraphicsContext.h"
#include "RenderBase.h"
#include "RSP_Parser.h"
#include "Video.h"
#include "../../Graphics/GBI.h"
#include "../../Graphics/RSP/RSP_state.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

#define RAM_SIZE 0x400000
static uint8_t ram[RAM_SIZE];

static uint32_t seed;
static uint32_t rnd(void) { seed = seed * 1103515245u + 12345u; return seed >> 8; }

static uint32_t h;
static void fold(uint32_t v)
{
   int i;
   for (i = 0; i < 4; i++)
      h = (h ^ ((v >> (i * 8)) & 0xFF)) * 16777619u;
}

/* ---- what Rice gives the manager ---- */
RICE_ALIGN(16, RDP_Options gRDP);
PluginStatus status;
WindowSettingStruct windowSetting;
GlobalOptions options;
FrameBufferOptions frameBufferOptions;
RomOptions currentRomOptions;
RomOptions defaultRomOptions;
GFX_INFO gfx_info;
struct gDPInfo gDP;
uint32_t g_dwRamSize = RAM_SIZE;
SetImgInfo g_CI;
SetImgInfo g_ZI;
RSPInfo __RSP;
static uint32_t vi_width_reg;

/* no image is one beside the picture (tools/test_rdp_images.c) */
bool RiceImage_Set(const SetImgInfo *ci) { (void)ci; return false; }
bool RiceImage_Wanted(void) { return false; }
void RiceImage_Begin(void) { }

void RiceGC_UpdateFrame(void) { fold(0xF4A); }

/* ---- the state the manager keeps ---- */
static void fold_state(void)
{
   int i;
   for (i = 0; i < 5; i++)
   {
      const RecentCIInfo *c = &g_RecentCIInfo[i];
      fold((uint32_t)(g_uRecentCIInfoPtrs[i] - g_RecentCIInfo));
      fold(c->dwWidth); fold(c->dwAddr); fold(c->dwHeight); fold(c->lastUsedFrame); fold(c->bUsedByVIAtFrame);
      fold(g_RecentVIOriginInfo[i].addr); fold(g_RecentVIOriginInfo[i].FrameCount);
   }
   fold(status.bCIBufferIsRendered); fold(status.bN64IsDrawingTextureBuffer); fold(status.bN64FrameBufferIsUsed);
   fold(status.curRenderBuffer); fold(status.curDisplayBuffer);
   fold(g_CI.dwAddr); fold(g_CI.dwFormat); fold(g_CI.dwSize); fold(g_CI.dwWidth); fold(g_CI.bpl);
   if (status.bN64IsDrawingTextureBuffer && g_CI.dwSize == G_IM_SIZ_8b && options.enableHackForGames != HACK_FOR_BANJO_TOOIE &&
         currentRomOptions.N64RenderToTextureEmuType != TXT_BUF_NONE)
      fold(g_droppedImageHeight);
}

/* ---- the runs ---- */
static const uint32_t addrs[] = { 0x100000, 0x125800, 0x200000, 0x300000, 0x3DA800, 0x080000, 0x100280, 0x3E0000 };
static const uint32_t widths[] = { 320, 64, 128, 512, 100, 240, 32, 640, 48, 200, 33, 65, 300 };
#define ZI_ADDR 0x300000
#define DL_PC   0x3F0000

/* mostly a few, now and then one of many, for every slot to fill */
static uint32_t pick_addr(void)
{
   if ((rnd() % 4) == 0)
      return 0x40000 + 0x8000 * (rnd() % 80);
   return addrs[rnd() % (sizeof(addrs) / sizeof(addrs[0]))];
}

/* at or by an edge of [base, base + size): one before, the first, the
   last, one past; or somewhere in it */
static uint32_t edge(uint32_t base, uint32_t size)
{
   switch (rnd() % 5)
   {
      case 0:  return base - 1;
      case 1:  return base;
      case 2:  return base + size - 1;
      case 3:  return base + size;
      default: return base + (size ? rnd() % size : 0);
   }
}

/* the ten commands after the CI's, and two past them */
static void write_dl(uint32_t width)
{
   int i, none = (rnd() % 6) == 0;   /* none of those looked for */
   for (i = 0; i < 12; i++)
   {
      uint32_t *w = (uint32_t *)(ram + DL_PC + i * 8), x1, y1;
      if (none && i < 10)
      {
         w[0] = w[1] = 0;
         continue;
      }
      x1 = (rnd() & 1) ? width : width - 1;
      y1 = rnd() % 300;
      switch (rnd() % 8)
      {
         case 0:  w[0] = (uint32_t)G_SETSCISSOR << 24;  w[1] = (rnd() % 1200); break;
         case 1:  w[0] = (uint32_t)G_SETFILLCOLOR << 24; w[1] = (rnd() & 1) ? 0xFFFCFFFC : rnd(); break;
         case 2:
         case 3:  w[0] = ((uint32_t)G_FILLRECT << 24) | ((x1 * 4) << 12) | (y1 * 4);
                  w[1] = (rnd() % 4) ? 0 : ((rnd() & 1) ? (((rnd() % 8) * 4) << 12) : (rnd() % 8) * 4); break;
         case 4:  w[0] = (uint32_t)G_TEXRECT << 24; w[1] = 0; break;
         case 5:  w[0] = (uint32_t)G_SETCIMG << 24; w[1] = 0; break;
         default: w[0] = 0; w[1] = 0; break;
      }
   }
}

static void settings(void)
{
   static const int hacks[] = { NO_HACK_FOR_GAME, HACK_FOR_MARIO_TENNIS, HACK_FOR_CONKER, HACK_FOR_BANJO_TOOIE };
   currentRomOptions.N64RenderToTextureEmuType = (rnd() % 4) ? TXT_BUF_IGNORE : TXT_BUF_NONE;
   currentRomOptions.screenUpdateSetting = (rnd() & 1) ? SCREEN_UPDATE_AT_CI_CHANGE : SCREEN_UPDATE_AT_VI_UPDATE;
   options.enableHackForGames = hacks[rnd() % 4];
   status.dwTvSystem = (rnd() & 1) ? TV_SYSTEM_PAL : TV_SYSTEM_NTSC;
}

static uint32_t run(uint32_t s, int steps)
{
   int n;

   seed = s;
   h = 2166136261u;
   memset(ram, 0, sizeof(ram));
   for (n = 0; n < 0x10000; n++)
      ram[rnd() % RAM_SIZE] = (uint8_t)rnd();
   memset(&status, 0, sizeof(status));
   memset(&g_CI, 0, sizeof(g_CI));
   memset(g_RecentCIInfo, 0, sizeof(RecentCIInfo) * 5);
   memset(g_RecentVIOriginInfo, 0, sizeof(RecentViOriginInfo) * 5);
   g_ZI.dwAddr = ZI_ADDR; g_ZI.dwFormat = G_IM_FMT_RGBA; g_ZI.dwSize = G_IM_SIZ_16b; g_ZI.dwWidth = 320;
   windowSetting.uViWidth = 320; windowSetting.uViHeight = 240;
   vi_width_reg = 320;
   status.gDlistCount = 1;
   settings();
   RiceFB_Initialize();

   for (n = 0; n < steps; n++)
   {
      uint32_t op = rnd() % 16;
      if (op < 6)
      {
         SetImgInfo ci;
         ci.dwFormat = (rnd() % 6) ? G_IM_FMT_RGBA : G_IM_FMT_I;
         ci.dwSize   = (rnd() % 5) ? G_IM_SIZ_16b : ((rnd() & 1) ? G_IM_SIZ_8b : G_IM_SIZ_32b);
         ci.dwWidth  = widths[rnd() % (sizeof(widths) / sizeof(widths[0]))];
         ci.dwAddr   = (rnd() % 32) ? pick_addr() : 0;
         ci.bpl      = ci.dwWidth << ci.dwSize >> 1;
         write_dl(ci.dwWidth);
         gRDP.scissor.left   = (rnd() % 4) ? 0 : 8;
         gRDP.scissor.top    = (rnd() % 4) ? 0 : 8;
         gRDP.scissor.right  = (rnd() & 1) ? (int)ci.dwWidth : 320;
         gRDP.scissor.bottom = (rnd() % 5) ? 240 : ((rnd() & 1) ? (int)(ci.dwWidth * 3 / 4) : (int)(rnd() % 300));
         gRDP.fillColor      = (rnd() & 1) ? 0x00FFFFF7 : rnd();
         RiceFB_SetCIAddr(&ci);
      }
      else if (op < 10)
         RiceFB_Begin();
      else if (op < 12)
      {
         /* by a recent CI: 2 widths on, within or by its first 4KB, or
            some widths on */
         const RecentCIInfo *c = g_uRecentCIInfoPtrs[rnd() % 5];
         uint32_t a;
         switch (rnd() % 4)
         {
            case 0:  a = c->dwAddr + 2 * vi_width_reg; break;
            case 1:  a = edge(c->dwAddr, 0x1000); break;
            case 2:  a = c->dwAddr + (1 + rnd() % 6) * c->dwWidth; break;
            default: a = pick_addr() + rnd() % 0x2000; break;
         }
         RiceFB_SetAddrBeDisplayed(a);
      }
      else if (op < 13)
      {
         /* (a game's own: as they are) */
         const uint32_t rt        = currentRomOptions.N64RenderToTextureEmuType;
         const HACK_FOR_GAMES hack = options.enableHackForGames;
         settings();
         options.enableHackForGames = hack;
         currentRomOptions.N64RenderToTextureEmuType = rt;
      }
      else if (op < 14)
      {
         /* to a frame some frames on from one recorded: by the 3 and 20
            the manager counts to */
         static const uint32_t ons[] = { 3, 4, 19, 20, 21 };
         uint32_t from = (rnd() & 1) ? g_uRecentCIInfoPtrs[rnd() % 5]->lastUsedFrame
                       : (rnd() & 1) ? g_uRecentCIInfoPtrs[rnd() % 5]->bUsedByVIAtFrame
                       : g_RecentVIOriginInfo[rnd() % 5].FrameCount;
         from += ons[rnd() % 5];
         if (from > status.gDlistCount)
            status.gDlistCount = from;
      }
      else
         status.gDlistCount += 1 + (rnd() % 2) * (rnd() % 30);
      fold_state();
   }

   return h;
}


/* ---- directed ---- */

/* the commands after the CI: up to four, NOOPs past them */
static void set_dl(uint32_t w0a, uint32_t w1a, uint32_t w0b, uint32_t w1b, uint32_t w0c, uint32_t w1c,
      uint32_t w0d, uint32_t w1d)
{
   uint32_t *w = (uint32_t *)(ram + DL_PC);
   memset(ram + DL_PC, 0, 12 * 8);
   w[0] = w0a; w[1] = w1a; w[2] = w0b; w[3] = w1b; w[4] = w0c; w[5] = w1c; w[6] = w0d; w[7] = w1d;
}
#define FILLRECT_W0(x1, y1) (((uint32_t)G_FILLRECT << 24) | (((x1) * 4) << 12) | ((y1) * 4))
#define FILLRECT_W1(x0, y0) ((((x0) * 4) << 12) | ((y0) * 4))
#define CMD(c)              ((uint32_t)(c) << 24)

/* a frame well on, nothing recorded, render textures on (the commands
   after the CI left as they are) */
static void fresh(void)
{
   seed = 11;
   memset(&status, 0, sizeof(status));
   memset(g_RecentCIInfo, 0, sizeof(RecentCIInfo) * 5);
   memset(g_RecentVIOriginInfo, 0, sizeof(RecentViOriginInfo) * 5);
   memset(&g_CI, 0, sizeof(g_CI));
   status.gDlistCount = 100;
   status.dwTvSystem = TV_SYSTEM_NTSC;
   currentRomOptions.N64RenderToTextureEmuType = TXT_BUF_IGNORE;
   currentRomOptions.screenUpdateSetting = SCREEN_UPDATE_AT_VI_UPDATE;
   options.enableHackForGames = NO_HACK_FOR_GAME;
   gRDP.scissor.left = gRDP.scissor.top = 0;
   gRDP.scissor.right = 320;
   gRDP.scissor.bottom = 240;
   gRDP.fillColor = 0;
   RiceFB_Initialize();
}

static void set_ci_of(uint32_t addr, uint32_t width, uint32_t fmt, uint32_t siz)
{
   SetImgInfo ci;
   ci.dwAddr = addr;
   ci.dwFormat = fmt;
   ci.dwSize = siz;
   ci.dwWidth = width;
   ci.bpl = width << siz >> 1;
   RiceFB_SetCIAddr(&ci);
}
static void set_ci(uint32_t addr, uint32_t width) { set_ci_of(addr, width, G_IM_FMT_RGBA, G_IM_SIZ_16b); }

/* the depth image set as the CI: drawn into as a texture, from the
   commands after it */
static bool di_is_texture(uint32_t fill)
{
   fresh();
   gRDP.fillColor = fill;
   g_CI.dwAddr = 0x100000;
   set_ci(ZI_ADDR, 320);
   return status.bN64IsDrawingTextureBuffer;
}

/* RDP_state.c's: what is behind a command in the RDP's own list */
static uint32_t rdp_list[8], rdp_words;
bool RDP_PeekCommand(uint32_t *at, uint32_t *w0, uint32_t *w1)
{
   if (*at + 2 > rdp_words)
      return false;
   *w0  = rdp_list[*at];
   *w1  = rdp_list[*at + 1];
   *at += 2;
   return true;
}

/* the same from such a list, with no display list at all */
static bool di_is_texture_rdp(uint32_t words)
{
   const int pci = __RSP.PCi;
   bool is;
   rdp_words  = words;
   __RSP.bLLE = true;
   __RSP.PCi  = -1;
   is = di_is_texture(0);
   __RSP.PCi  = pci;
   __RSP.bLLE = false;
   return is;
}

static void directed(void)
{
   rdp_list[0] = CMD(G_SETFILLCOLOR);
   rdp_list[1] = 0xFFFCFFFC;
   rdp_list[2] = FILLRECT_W0(320, 240);
   rdp_list[3] = FILLRECT_W1(0, 0);
   rdp_list[4] = CMD(G_SETCIMG);
   CHECK(!di_is_texture_rdp(6));   /* cleared */
   CHECK(!di_is_texture_rdp(2));   /* a list that ends there */
   rdp_list[1] = 0x00010001;
   CHECK(di_is_texture_rdp(6));    /* drawn into */
   /* the depth image as a texture: from a fill colour, a full fill and
      the next CI, in the first ten commands */
   set_dl(0, 0, 0, 0, 0, 0, 0, 0);
   CHECK(di_is_texture(0));
   set_dl(CMD(G_SETFILLCOLOR), 0xFFFCFFFC, CMD(G_SETCIMG), 0, 0, 0, 0, 0);
   CHECK(!di_is_texture(0));
   set_dl(CMD(G_SETSCISSOR), 0, CMD(G_SETFILLCOLOR), 0xFFFCFFFC, CMD(G_SETCIMG), 0, 0, 0);
   CHECK(!di_is_texture(0));
   set_dl(CMD(G_SETFILLCOLOR), 0xFFFCFFFC, CMD(G_TEXRECT), 0, CMD(G_SETCIMG), 0, 0, 0);
   CHECK(di_is_texture(0));
   set_dl(CMD(G_SETCIMG), 0, CMD(G_SETFILLCOLOR), 0xFFFCFFFC, CMD(G_SETCIMG), 0, 0, 0);
   CHECK(di_is_texture(0));
   set_dl(FILLRECT_W0(320, 240), FILLRECT_W1(0, 0), 0, 0, 0, 0, 0, 0);
   CHECK(!di_is_texture(0x00FFFFF7));
   set_dl(FILLRECT_W0(320, 240), FILLRECT_W1(0, 0), 0, 0, 0, 0, 0, 0);
   CHECK(di_is_texture(0x12345678));
   set_dl(FILLRECT_W0(319, 240), FILLRECT_W1(0, 0), 0, 0, 0, 0, 0, 0);
   CHECK(!di_is_texture(0x00FFFFF7));
   set_dl(FILLRECT_W0(318, 240), FILLRECT_W1(0, 0), CMD(G_SETFILLCOLOR), 0xFFFCFFFC, CMD(G_SETCIMG), 0, 0, 0);
   CHECK(!di_is_texture(0x12345678));
   set_dl(CMD(G_SETFILLCOLOR), 0x1234, FILLRECT_W0(320, 240), FILLRECT_W1(0, 0), 0, 0, 0, 0);
   CHECK(di_is_texture(0x00FFFFF7));
   set_dl(CMD(G_SETFILLCOLOR), 0xFFFCFFFC, FILLRECT_W0(320, 240), FILLRECT_W1(0, 0), 0, 0, 0, 0);
   CHECK(!di_is_texture(0x12345678));
   /* not a full fill: from x 1 or y 1, so the fill colour and CI decide */
   set_dl(FILLRECT_W0(320, 240), FILLRECT_W1(1, 0), CMD(G_SETFILLCOLOR), 0xFFFCFFFC, CMD(G_SETCIMG), 0, 0, 0);
   CHECK(!di_is_texture(0x12345678));
   set_dl(FILLRECT_W0(320, 240), FILLRECT_W1(0, 1), CMD(G_SETFILLCOLOR), 0xFFFCFFFC, CMD(G_SETCIMG), 0, 0, 0);
   CHECK(!di_is_texture(0x12345678));
   set_dl(FILLRECT_W0(320, 240), FILLRECT_W1(1, 0), 0, 0, 0, 0, 0, 0);
   CHECK(di_is_texture(0x00FFFFF7));
   set_dl(FILLRECT_W0(320, 240), FILLRECT_W1(0, 1), 0, 0, 0, 0, 0, 0);
   CHECK(di_is_texture(0x00FFFFF7));

   /* a CI shown by the VI up to four of its widths on is a frame buffer,
      not five on; nor once 20 frames have gone */
   {
      static const struct { uint32_t widths, frames; bool texture; } c[] = {
         { 4, 19, false }, { 5, 19, true }, { 4, 20, true }, { 1, 0, false } };
      unsigned k;
      set_dl(0, 0, 0, 0, 0, 0, 0, 0);
      for (k = 0; k < sizeof(c) / sizeof(c[0]); k++)
      {
         fresh();
         RiceFB_SetAddrBeDisplayed(0x100000 + c[k].widths * 320);
         status.gDlistCount += c[k].frames;
         set_ci(0x100000, 320);
         CHECK(status.bN64IsDrawingTextureBuffer == c[k].texture);
      }
      /* a CI seen: shown less than 20 frames ago */
      for (k = 19; k <= 20; k++)
      {
         fresh();
         RiceFB_SetAddrBeDisplayed(0x100000 + 640);   /* a frame buffer */
         set_ci(0x100000, 320);
         RiceFB_Begin();     /* into the recent CIs */
         RiceFB_SetAddrBeDisplayed(0x100000);
         status.gDlistCount += k;
         set_ci(0x100000, 320);
         CHECK(status.bN64IsDrawingTextureBuffer == (k == 20));
      }
   }

   /* the CI's height: from a full fill, the scissor, or a guess for
      NTSC and PAL, held to the scissor and to the end of RDRAM */
   {
      static const struct { uint32_t addr, w, pal, fill, sl, sb, height; } c[] = {
         { 0x100000, 64, 0, 64,  0, 240, 64 },
         { 0x100000, 64, 0, 0,   0, 40,  40 },
         { 0x100000, 64, 0, 0,   8, 240, 48 },
         { 0x100000, 64, 1, 0,   8, 240, 52 },
         { 0x100000, 64, 0, 0,   8, 30,  30 },
         { 0x100000, 64, 0, 0,   8, 1,   1 },
         /* past the end: what is left */
         { RAM_SIZE - 64 * 20, 64, 0, 0, 8, 240, 20 },
         { RAM_SIZE - 64 * 30, 64, 1, 0, 8, 240, 30 },
         { RAM_SIZE - 64 * 60, 64, 1, 0, 8, 240, 52 },
      };
      unsigned k;
      for (k = 0; k < sizeof(c) / sizeof(c[0]); k++)
      {
         fresh();
         status.dwTvSystem = c[k].pal ? TV_SYSTEM_PAL : TV_SYSTEM_NTSC;
         gRDP.scissor.left = c[k].sl;
         gRDP.scissor.right = 64;
         gRDP.scissor.bottom = c[k].sb;
         set_dl(c[k].fill ? FILLRECT_W0(64, c[k].fill) : 0, 0, 0, 0, 0, 0, 0, 0);
         set_ci_of(c[k].addr, c[k].w, G_IM_FMT_CI, G_IM_SIZ_8b);
         CHECK(status.bN64IsDrawingTextureBuffer);
         CHECK(g_droppedImageHeight == c[k].height);
      }
   }

#ifndef RICE_FB_GOLDEN
   /* whose texels are copied into RDRAM */
   fresh();
   set_dl(0, 0, 0, 0, 0, 0, 0, 0);
   gDP.tiles[2].format = G_IM_FMT_CI;
   gDP.tiles[2].size = G_IM_SIZ_8b;
   set_ci_of(0x100000, 320, G_IM_FMT_CI, G_IM_SIZ_8b);
   CHECK(RiceFB_TakesTexels(2) && !RiceFB_TakesTexels(3));
   currentRomOptions.N64RenderToTextureEmuType = TXT_BUF_NONE;
   CHECK(!RiceFB_TakesTexels(2));
   currentRomOptions.N64RenderToTextureEmuType = TXT_BUF_IGNORE;
   options.enableHackForGames = HACK_FOR_BANJO_TOOIE;
   set_ci_of(0x100000, 320, G_IM_FMT_CI, G_IM_SIZ_8b);
   CHECK(g_droppedImageHeight == 0);         /* none of its rows */
   options.enableHackForGames = NO_HACK_FOR_GAME;
   set_ci_of(0x100000, 320, G_IM_FMT_I, G_IM_SIZ_8b);
   CHECK(!RiceFB_TakesTexels(2));
   set_ci_of(0x100000, 100, G_IM_FMT_RGBA, G_IM_SIZ_16b);
   CHECK(!RiceFB_TakesTexels(2));
#endif
}

#define RUNS 24

#ifdef RICE_FB_GOLDEN
int main(void)
{
   int r;
   gfx_info.RDRAM = ram;
   gfx_info.VI_WIDTH_REG = &vi_width_reg;
   __RSP.PCi = 0;
   __RSP.PC[0] = DL_PC;
   for (r = 0; r < RUNS; r++)
      printf("   0x%08xu,%s", (unsigned)run(0x9E3779B9u * (r + 1), 600), (r % 4 == 3) ? "\n" : "");
   directed();
   return failures != 0;
}
#else

static const uint32_t golden[RUNS] = {
  0xed6172fau,   0xbb0c0b81u,   0xf165aa84u,   0x0d0d471fu,
  0x779afc90u,   0xfc88a291u,   0x96b323ebu,   0xd18ebfa2u,
  0x9151c252u,   0xd4aee471u,   0xb23ee7c3u,   0x2e203198u,
  0xb5d5553au,   0x357e485du,   0x8dd57e02u,   0x71fdb9dcu,
  0xe74be2e0u,   0x555c540au,   0x4c9b68afu,   0x786e40dau,
  0x4607b9b1u,   0x46f22735u,   0x5d410262u,   0xaa9c8ce7u
};

int main(void)
{
   int r;

   gfx_info.RDRAM = ram;
   gfx_info.VI_WIDTH_REG = &vi_width_reg;
   __RSP.PCi = 0;
   __RSP.PC[0] = DL_PC;

   for (r = 0; r < RUNS; r++)
   {
      uint32_t got;
      got = run(0x9E3779B9u * (r + 1), 600);
      if (got != golden[r])
      {
         printf("FAILED run %d: 0x%08x, the C++ gave 0x%08x\n", r, (unsigned)got, (unsigned)golden[r]);
         failures++;
      }
   }

   directed();

   if (failures)
      return 1;
   printf("rice frame buffers: ok\n");
   return 0;
}
#endif
