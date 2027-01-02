/*
* Glide64 - Glide video plugin for Nintendo 64 emulators.
* Copyright (c) 2002  Dave2001
* Copyright (c) 2003-2009  Sergey 'Gonetz' Lipski
*
* This program is free software; you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation; either version 2 of the License, or * any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program; if not, write to the Free Software
* Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
*/

//****************************************************************
//
// Glide64 - Glide Plugin for Nintendo 64 emulators
// Project started on December 29th, 2001
//
// Authors:
// Dave2001, original author, founded the project in 2001, left it in 2002
// Gugaman, joined the project in 2002, left it in 2002
// Sergey 'Gonetz' Lipski, joined the project in 2002, main author since fall of 2002
// Hiroshi 'KoolSmoky' Morii, joined the project in 2007
//
//****************************************************************
//
// To modify Glide64:
// * Write your name and (optional)email, commented by your work, so I know who did it, and so that you can find which parts you modified when it comes time to send it to me.
// * Do NOT send me the whole project or file that you modified.  Take out your modified code sections, and tell me where to put them.  If people sent the whole thing, I would have many different versions, but no idea how to combine them all.
//
//****************************************************************

#include <math.h>
#include <encodings/crc32.h>
#include "../../Graphics/RDP/rdp_load.h"
#include "Gfx_1.3.h"
#include "3dmath.h"
#include "Util.h"
#include "Combine.h"
#include "TexCache.h"
#include "FBImages.h"
#include "Framebuffer_glide64.h"
#include "Glide64_UCode.h"
#include "GlideExtensions.h"
#include "rdp.h"
#include "../../libretro/libretro_private.h"
#include "../../Graphics/GBI.h"
#include "../../Graphics/HLE/Microcode/Fast3D.h"
#include "../../Graphics/RDP/gDP_funcs_C.h"
#include "../../Graphics/RSP/gSP_funcs_C.h"
#include "../../Graphics/RDP/RDP_state.h"
#include "../../Graphics/RDP/gDP_state.h"
#include "../../Graphics/RDP/rdp_texrect.h"
#include "../../Graphics/RSP/RSP_state.h"
#include "../../Graphics/RSP/rsp_othermode.h"
#include "../../Graphics/RSP/rsp_s2dex.h"
#include "../../Graphics/rdp_coverage.h"

/* ---- coverage the game reads back (Graphics/rdp_coverage.h) ---- */

static void clip_to_scissor(int32_t *_ulx, int32_t *_uly, int32_t *_lrx, int32_t *_lry)
{
   if (*_ulx < g_gdp.__clip.xh) *_ulx = g_gdp.__clip.xh;
   if (*_uly < g_gdp.__clip.yh) *_uly = g_gdp.__clip.yh;
   if (*_lrx > g_gdp.__clip.xl) *_lrx = g_gdp.__clip.xl;
   if (*_lry > g_gdp.__clip.yl) *_lry = g_gdp.__clip.yl;
}

/* A rectangle drawing memory coverage writes it, as full coverage, in
 * RDRAM: the GPU's image of it keeps none, and a game can read it.
 * (@_lrx, @_lry) is the command's, not through it in one cycle. */
static void coverage_fill(int32_t _ulx, int32_t _uly, int32_t _lrx, int32_t _lry)
{
   if (gDP.otherMode.cycleType != G_CYC_1CYCLE || !rdpcvg_draws_coverage(gDP.otherMode.l))
      return;
   clip_to_scissor(&_ulx, &_uly, &_lrx, &_lry);
   rdpcvg_fill((uint8_t*)gfx_info.RDRAM, BMASK + 1, g_gdp.fb_address, (uint32_t)g_gdp.fb_width,
         (uint32_t)g_gdp.fb_size, _ulx, _uly, _lrx, _lry,
         ((uint32_t)g_gdp.blend_color.r << 16) | ((uint32_t)g_gdp.blend_color.g << 8) | (uint32_t)g_gdp.blend_color.b);
}

/* A texture rectangle copying a tile's texels into an 8-bit image, such as
 * that coverage, writes them in RDRAM */
static RDPCVG_COLD void coverage_texrect(uint32_t _w0, uint32_t _w1, uint32_t _w2, uint32_t _w3)
{
   const int32_t tileno = (int32_t)((_w1 >> 24) & 7);
   const double dsdx = (int16_t)(_w3 >> 16) / 1024.0;
   const double dtdy = (int16_t)(_w3 & 0xFFFF) / 1024.0;
   const int flip    = ((_w0 >> 24) & 0x3F) == 0x25;
   int32_t ulx = (int32_t)((_w1 >> 14) & 0x3FF), uly = (int32_t)((_w1 >> 2) & 0x3FF);
   int32_t lrx = (int32_t)((_w0 >> 14) & 0x3FF), lry = (int32_t)((_w0 >> 2) & 0x3FF);
   const int32_t ulx0 = ulx, uly0 = uly;
   int32_t step;
   rdpcvg_tile tile;

   tile.tmem   = (const uint8_t*)g_gdp.tmem;
   tile.first  = (uint32_t)g_gdp.tile[tileno].tmem;
   tile.line   = (uint32_t)g_gdp.tile[tileno].line;
   tile.size   = (uint32_t)g_gdp.tile[tileno].size;
   tile.format = (uint32_t)g_gdp.tile[tileno].format;
   tile.width  = (uint32_t)(g_gdp.tile[tileno].sl - g_gdp.tile[tileno].sh + 1);
   tile.height = (uint32_t)(g_gdp.tile[tileno].tl - g_gdp.tile[tileno].th + 1);
   step = rdpcvg_texel_copy(gDP.otherMode.cycleType, gDP.otherMode.l, (uint32_t)g_gdp.combine.mul_rgb1,
         (uint32_t)g_gdp.combine.add_rgb1, (uint32_t)g_gdp.fb_size, &tile, rdp.tlut_mode != 0, dsdx, dtdy, flip);
   if (!step)
      return;
   if (gDP.otherMode.cycleType == G_CYC_COPY)
   {
      lrx++;
      lry++;
   }
   clip_to_scissor(&ulx, &uly, &lrx, &lry);
   rdpcvg_texrect_8((uint8_t*)gfx_info.RDRAM, BMASK + 1, g_gdp.fb_address, (uint32_t)g_gdp.fb_width,
         ulx, uly, lrx, lry, ((int16_t)(_w2 >> 16) >> 5) - g_gdp.tile[tileno].sh + (ulx - ulx0),
         ((int16_t)(_w2 & 0xFFFF) >> 5) - g_gdp.tile[tileno].th + (uly - uly0), step, &tile);
}

/* angrylion's macro, helps to cut overflowed values. */
#define SIGN16(x) (int16_t)(x)

/* positional and texel coordinate clipping */
#define CCLIP2(ux,lx,ut,lt,un,ln,uc,lc) \
		if (ux > lx || lx < uc || ux > lc) return; \
		if (ux < uc) { \
			float p = (uc-ux)/(lx-ux); \
			ut = p*(lt-ut)+ut; \
			un = p*(ln-un)+un; \
			ux = uc; \
		} \
		if (lx > lc) { \
			float p = (lc-ux)/(lx-ux); \
			lt = p*(lt-ut)+ut; \
			ln = p*(ln-un)+un; \
			lx = lc; \
		}

int dzdx   = 0;

const char *ACmp[] = { "NONE", "THRESHOLD", "UNKNOWN", "DITHER" };

const char *Mode0[] = { "COMBINED",    "TEXEL0",
            "TEXEL1",     "PRIMITIVE",
            "SHADE",      "ENVIORNMENT",
            "1",        "NOISE",
            "0",        "0",
            "0",        "0",
            "0",        "0",
            "0",        "0" };

const char *Mode1[] = { "COMBINED",    "TEXEL0",
            "TEXEL1",     "PRIMITIVE",
            "SHADE",      "ENVIORNMENT",
            "CENTER",     "K4",
            "0",        "0",
            "0",        "0",
            "0",        "0",
            "0",        "0" };

const char *Mode2[] = { "COMBINED",    "TEXEL0",
            "TEXEL1",     "PRIMITIVE",
            "SHADE",      "ENVIORNMENT",
            "SCALE",      "COMBINED_ALPHA",
            "T0_ALPHA",     "T1_ALPHA",
            "PRIM_ALPHA",   "SHADE_ALPHA",
            "ENV_ALPHA",    "LOD_FRACTION",
            "PRIM_LODFRAC",   "K5",
            "0",        "0",
            "0",        "0",
            "0",        "0",
            "0",        "0",
            "0",        "0",
            "0",        "0",
            "0",        "0",
            "0",        "0" };

const char *Mode3[] = { "COMBINED",    "TEXEL0",
            "TEXEL1",     "PRIMITIVE",
            "SHADE",      "ENVIORNMENT",
            "1",        "0" };

const char *Alpha0[] = { "COMBINED",   "TEXEL0",
            "TEXEL1",     "PRIMITIVE",
            "SHADE",      "ENVIORNMENT",
            "1",        "0" };

#define Alpha1 Alpha0
const char *Alpha2[] = { "LOD_FRACTION", "TEXEL0",
            "TEXEL1",     "PRIMITIVE",
            "SHADE",      "ENVIORNMENT",
            "PRIM_LODFRAC",   "0" };
#define Alpha3 Alpha0

const char *FBLa[] = { "G_BL_CLR_IN", "G_BL_CLR_MEM", "G_BL_CLR_BL", "G_BL_CLR_FOG" };
const char *FBLb[] = { "G_BL_A_IN", "G_BL_A_FOG", "G_BL_A_SHADE", "G_BL_0" };
const char *FBLc[] = { "G_BL_CLR_IN", "G_BL_CLR_MEM", "G_BL_CLR_BL", "G_BL_CLR_FOG"};
const char *FBLd[] = { "G_BL_1MA", "G_BL_A_MEM", "G_BL_1", "G_BL_0" };

const char *str_zs[] = { "G_ZS_PIXEL", "G_ZS_PRIM" };

const char *str_yn[] = { "NO", "YES" };
const char *str_offon[] = { "OFF", "ON" };

const char *str_cull[] = { "DISABLE", "FRONT", "BACK", "BOTH" };

// I=intensity probably
const char *str_format[] = { "RGBA", "YUV", "CI", "IA", "I", "?", "?", "?" };
const char *str_size[]   = { "4bit", "8bit", "16bit", "32bit" };
const char *str_cm[]     = { "WRAP/NO CLAMP", "MIRROR/NO CLAMP", "WRAP/CLAMP", "MIRROR/CLAMP" };
const char *str_lod[]    = { "1", "2", "4", "8", "16", "32", "64", "128", "256", "512", "1024", "2048" };
const char *str_aspect[] = { "1x8", "1x4", "1x2", "1x1", "2x1", "4x1", "8x1" };

const char *str_filter[] = { "Point Sampled", "Average (box)", "Bilinear" };

const char *str_tlut[]   = { "TT_NONE", "TT_UNKNOWN", "TT_RGBA_16", "TT_IA_16" };

const char *str_dither[] = { "Pattern", "~Pattern", "Noise", "None" };

const char *CIStatus[]   = { "ci_main", "ci_zimg", "ci_unknown",  "ci_useless",
                            "ci_image", "ci_old_copy", "ci_copy", "ci_copy_self",
                            "ci_zcopy", "ci_aux", "ci_aux_copy" };

//static variables

uint32_t frame_count;  // frame counter

int ucode_error_report = true;

uint8_t microcode[4096];
uint32_t uc_crc;

/* ** UCODE FUNCTIONS ** */
#include "../../../Graphics/RSP/rsp_branch.h"
#include "../../../Graphics/RSP/rsp_clip.h"
#include "ucode.h"
#include "glide64_gDP.h"
#include "glide64_gSP.h"
#include "ucode00.h"
#include "ucode01.h"
#include "ucode02.h"
#include "ucode03.h"
#include "ucode04.h"
#include "ucode05.h"
#include "ucode06.h"
#include "ucode07.h"
#include "ucode08.h"
#include "ucode09.h"
#include "ucode_f3dtexa.h"
#include "ucode09rdp.h"
#include "turbo3D.h"
#include "ucode_f3dex2acclaim.h"

static int reset = 0;
int old_ucode = -1;

void (*_gSPVertex)(uint32_t addr, uint32_t n, uint32_t v0);

void rdp_setfuncs(void)
{
   if (settings.hacks & hack_Makers)
   {
      if (log_cb)
         log_cb(RETRO_LOG_INFO, "Applying Mischief Makers function pointer table tweak...\n");
      gfx_instruction[0][191] = uc0_tri1_mischief;
   }
}

void rdp_new(void)
{
   unsigned i;
   unsigned      cpu = 0;
   rdp.vtx           = (VERTEX*)calloc(MAX_VTX, sizeof(VERTEX));
   rdp.frame_buffers = (COLOR_IMAGE*)calloc(NUMTEXBUF+2, sizeof(COLOR_IMAGE));

   for (i = 0; i < MAX_TMU; i++)
   {
      rdp.cache[i] = (CACHE_LUT*)calloc(MAX_CACHE, sizeof(CACHE_LUT));
      rdp.cur_cache[i]   = 0;
   }

   if (perf_get_cpu_features_cb)
      cpu = perf_get_cpu_features_cb();

   _gSPVertex = glide64gSPVertex;

   gSP.objMatrix.A          = 1.0f;
   gSP.objMatrix.B          = 0.0f;
   gSP.objMatrix.C          = 0.0f;
   gSP.objMatrix.D          = 1.0f;
   gSP.objMatrix.X          = 0.0f;
   gSP.objMatrix.Y          = 0.0f;
   gSP.objMatrix.baseScaleX = 1.0f;
   gSP.objMatrix.baseScaleY = 1.0f;

   gSP.matrix.billboard  = 0;
}

void rdp_free(void)
{
   int i;

   for (i = 0; i < MAX_TMU; i++)
   {
      if (rdp.cache[i])
      {
         free(rdp.cache[i]);
         rdp.cache[i] = NULL;
      }
   }

   if (rdp.vtx)
      free(rdp.vtx);
   rdp.vtx           = NULL;

   if (rdp.frame_buffers)
      free(rdp.frame_buffers);
   rdp.frame_buffers = NULL;

}

/* what was drawn last came as RDP lists */
bool glide64_drawing_rdp_lists = false;

void rdp_reset(void)
{
   int i;
   reset                = 1;
   rdp_drew_what_is_shown = false;
   dlist_drew_what_is_shown = false;
   swap_owed = GLIDE64_SWAP_NONE;
   glide64_drawing_rdp_lists = false;
   RDP_ResetList();

   if (!rdp.vtx)
      return;

   gDPSetScissor(
         0,             /* mode */
         0,             /* ulx  */
         0,             /* uly  */
         320,           /* lrx  */
         240            /* lry  */
         );

   gDP.otherMode.h      = RSP_OTHERMODE_FIRST_H;
   gDP.otherMode.l      = 0;
   rdp.vi_org_reg       = *gfx_info.VI_ORIGIN_REG;
   gSP.viewport.vscale[2]    = 32.0f * 511.0f;
   gSP.viewport.vtrans[2]    = 32.0f * 511.0f;
   rdp.clip_ratio       = 1.0f;
   /* the microcodes' own (rsp_normals.h) */
   rdp.lookat[0][1]     = rdp.lookat[1][0] = 1.0f;
   gSP.lookatEnable     = true;
   rdp.allow_combine    = 1;
   g_gdp.flags          = UPDATE_SCISSOR | UPDATE_COMBINE | UPDATE_ZBUF_ENABLED | UPDATE_CULL_MODE;
   rdp.maincimg[0].addr = rdp.maincimg[1].addr = rdp.last_drawn_ci_addr = 0x7FFFFFFF;
}

/******************************************************************
Function: ProcessDList
Purpose:  This function is called when there is a Dlist to be
processed. (High level GFX list)
input:    none
output:   none
*******************************************************************/
void DetectFrameBufferUsage(void);
uint32_t fbreads_front = 0;
uint32_t fbreads_back = 0;
int cpu_fb_read_called = false;
int cpu_fb_write_called = false;
int cpu_fb_write = false;
int cpu_fb_ignore = false;
int CI_SET = true;
uint32_t swapped_addr = 0;
int depth_buffer_fog;
int SwapOK = true;
/* an RDP list drew into the image the VI was showing */
bool rdp_drew_what_is_shown = false;
/* a display list did, and swapped nothing itself */
bool dlist_drew_what_is_shown = false;
int swap_owed = GLIDE64_SWAP_NONE;
/* the first color image of the list, 0xffffffff before there is one */
static uint32_t list_first_image = 0xffffffff;

/* Does the VI show the color image that is drawn to? Its origin is that
 * image's address, or a line further in for one field of two. */
static bool drawing_what_is_shown(void)
{
   const uint32_t line   = (gDP.colorImage.width << g_gdp.fb_size) >> 1;
   const uint32_t offset = (*gfx_info.VI_ORIGIN_REG & BMASK) - gDP.colorImage.address;

   return g_gdp.zb_address != gDP.colorImage.address && offset <= 2 * line;
}


/* The table a microcode's lists are looked through by for the images they draw
 * to (ucodeFB.h): another's where its commands for that are the same, or -1 */
static int fb_table_of(int ucode)
{
   switch (ucode)
   {
      case ucode_F3DTEXA:       return ucode_Fast3D;
      case ucode_F3DEX2ACCLAIM: return ucode_F3DEX2;
      default:                  return ucode >= 0 && ucode <= ucode_CBFD ? ucode : -1;
   }
}

void glide64ProcessDList(void)
{
  uint32_t dlist_start, dlist_length, a, without = 0;

  glide64_drawing_rdp_lists   = false;
  no_dlist            = false;
  update_screen_count = 0;
  ChangeSize();

  if (reset)
  {
    reset = 0;
    if (settings.autodetect_ucode)
    {
      // Thanks to ZeZu for ucode autodetection!!!
      uint32_t startUcode = *(uint32_t*)(gfx_info.DMEM+0xFD0);
      memcpy (microcode, gfx_info.RDRAM+startUcode, 4096);
      microcheck ();
    }
    else
      memset (microcode, 0, 4096);
  }
  else if ( ((old_ucode == ucode_S2DEX) && (settings.ucode == ucode_F3DEX)) || settings.force_microcheck)
  {
    uint32_t startUcode = *(uint32_t*)(gfx_info.DMEM+0xFD0);
    memcpy (microcode, gfx_info.RDRAM+startUcode, 4096);
    microcheck ();
  }

  if (exception)
    return;

  /* Set states */
  if (settings.swapmode > 0)
    SwapOK                            = true;

  rdp.updatescreen                    = 1;
  list_first_image                    = 0xffffffff;

  gSP.matrix.modelViewi               = 0; /* 0 matrices so far in stack */
  /* in the microcode's data, which a task comes with, there are no segments */
  memset(gSP.segment, 0, sizeof(gSP.segment));
  //stack_size can be less then 32! Important for Silicon Vally. Thanks Orkin!
  gSP.matrix.stackSize                = MIN(32, (*(uint32_t*)(gfx_info.DMEM+0x0FE4))>>6);
  if (gSP.matrix.stackSize == 0)
    gSP.matrix.stackSize              = 32;
  rdp.fb_drawn                        = false;
  rdp.fb_drawn_front                  = false;
  g_gdp.flags                         = 0x7FFFFFFF;  /* All but clear cache */
  gSP.geometryMode                    = 0;
  rdp.maincimg[1]                     = rdp.maincimg[0];
  rdp.skip_drawing                    = false;
  rdp.s2dex_tex_loaded                = false;
  rdp.bg_image_height                 = 0xFFFF;
  fbreads_front                       = 0;
  fbreads_back                        = 0;
  gSP.fog.multiplier                  = 0;
  gSP.fog.offset                      = 0;

  if (rdp.vi_org_reg != *gfx_info.VI_ORIGIN_REG)		
     rdp.tlut_mode     = 0; /* is it correct? */

  rdp.scissor_set                     = false;
  gSP.DMAOffsets.tex_offset           = 0;
  gSP.DMAOffsets.tex_count            = 0;
  cpu_fb_write                        = false;
  cpu_fb_read_called                  = false;
  cpu_fb_write_called                 = false;
  cpu_fb_ignore                       = false;
  part_framebuf.d_ul_x                              = 0xffff;
  part_framebuf.d_ul_y                              = 0xffff;
  part_framebuf.d_lr_x                              = 0;
  part_framebuf.d_lr_y                              = 0;
  depth_buffer_fog                    = true;

  FBImages_StartList();
  //analyze possible frame buffer usage
  if (fb_emulation_enabled && fb_table_of(settings.ucode) >= 0)
    DetectFrameBufferUsage();
  if (!(settings.hacks&hack_Lego) || rdp.num_of_ci > 1)
    rdp.last_bg = 0;
  //* End of set states *//

  // Get the start of the display list and the length of it
  dlist_start = *(uint32_t*)(gfx_info.DMEM+0xFF0);
  dlist_length = *(uint32_t*)(gfx_info.DMEM+0xFF4);

  // Do nothing if dlist is empty
  if (dlist_start == 0)
     return;

  if (cpu_fb_write == true)
    DrawPartFrameBufferToScreen();
  if ((settings.hacks&hack_Tonic) && dlist_length < 16)
  {
    gdp_full_sync(__RSP.w0, __RSP.w1);
    FRDP_E("DLIST is too short!\n");
    return;
  }

  /* a list that is not looked through for its images is drawn without them */
  if (fb_table_of(settings.ucode) < 0)
  {
    without = settings.frame_buffer & fb_emulation;
    settings.frame_buffer &= ~fb_emulation;
  }

  // Start executing at the start of the display list
  __RSP.PCi           = 0;
  __RSP.PC[__RSP.PCi] = dlist_start;
  __RSP.count         = -1;
  uc0_startothermode(*(uint32_t*)(gfx_info.DMEM+0xFD8));
  uc6_startobjects();
  uc2_named(*(uint32_t*)(gfx_info.DMEM+0xFD8));
  __RSP.halt          = 0;

  if (settings.ucode == ucode_Turbo3d || settings.ucode == ucode_T3DUX)
     Turbo3D(settings.ucode == ucode_T3DUX);
  else if (settings.ucode >= 0) /* (-1 is one there are no commands for) */
  {
     /* A display list that never ends (one read with the wrong
      * microcode's table, where its end is some other command, or one a
      * game left broken) walks RDRAM round and round: stop once it has
      * run as many commands as RDRAM holds. */
     uint32_t commands_left = (BMASK + 1) >> 3;

     /* MAIN PROCESSING LOOP */
     do
     {
        if (commands_left-- == 0)
           break;

        /* Get the address of the next command */
        a        = __RSP.PC[__RSP.PCi] & BMASK;

        /* Load the next command and its input */
        __RSP.w0 = ((uint32_t*)gfx_info.RDRAM)[a>>2];   // \ Current command, 64 bit
        __RSP.w1 = ((uint32_t*)gfx_info.RDRAM)[(a>>2)+1]; // /
        /* RDP state's w2 and w3 are filled only when needed, by the function that needs them */

#ifdef LOG_COMMANDS
        // Output the address before the command
        FRDP ("%08lx (c0:%08lx, c1:%08lx): ", a, __RSP.w0, __RSP.w1);
#endif

        // Go to the next instruction
        __RSP.PC[__RSP.PCi] = (a+8) & BMASK;

        // Process this instruction
        gfx_instruction[settings.ucode][__RSP.w0 >> 24](__RSP.w0, __RSP.w1);

        RSP_CheckDLCounter();
     } while (!__RSP.halt);
  }

  FBImages_EndList();
  if (fb_emulation_enabled)
  {
    rdp.scale_x = rdp.scale_x_bak;
    rdp.scale_y = rdp.scale_y_bak;
  }
  settings.frame_buffer |= without;
  /* the subscreen-delay white copy was the frame-skipping path's; with a
   * frame presented every VI it never applies */
  if (settings.frame_buffer & fb_ref)
    CopyFrameBuffer();

  if ((settings.hacks&hack_TGR2) && rdp.vi_org_reg != *gfx_info.VI_ORIGIN_REG && CI_SET)
  {
    newSwapBuffers ();
    CI_SET = false;
  }

  dlist_drew_what_is_shown = settings.swapmode > 0 && SwapOK && drawing_what_is_shown();
}

static void colorimage_yoshis_story_memrect(uint16_t ul_x, uint16_t ul_y, 
      uint16_t lr_x, uint16_t lr_y, uint16_t tileno)
{
  uint32_t y;
  uint32_t off_x     = ((__RDP.w2 & 0xFFFF0000) >> 16) >> 5;
  uint32_t off_y     = ((__RDP.w2 & 0x0000FFFF) >> 5);
  uint32_t width     = lr_x - ul_x;
  uint32_t tex_width = g_gdp.tile[tileno].line << 3;
  uint8_t *texaddr   = (uint8_t*)(gfx_info.RDRAM + rdp.addr[g_gdp.tile[tileno].tmem] + tex_width*off_y + off_x);
  uint8_t *fbaddr    = (uint8_t*)(gfx_info.RDRAM + gDP.colorImage.address + ul_x);

  if (lr_y > g_gdp.__clip.yl)
    lr_y = g_gdp.__clip.yl;

  for (y = ul_y; y < lr_y; y++)
  {
    uint8_t *src = (uint8_t*)(texaddr + (y - ul_y) * tex_width);
    uint8_t *dst = (uint8_t*)(fbaddr + y * gDP.colorImage.width);
    memcpy (dst, src, width);
  }
}

static void colorimage_palette_modification(void)
{
   unsigned i;

   uint8_t envr        = (uint8_t)(g_gdp.env_color.r * 0.0039215689f * 31.0f);
   uint8_t envg        = (uint8_t)(g_gdp.env_color.g * 0.0039215689f * 31.0f);
   uint8_t envb        = (uint8_t)(g_gdp.env_color.b * 0.0039215689f * 31.0f);
   uint16_t env16      = (uint16_t)((envr<<11)|(envg<<6)|(envb<<1)|1);
   uint16_t prmr       = (uint8_t)(g_gdp.prim_color.r * 0.0039215689f * 31.0f);
   uint16_t prmg       = (uint8_t)(g_gdp.prim_color.g * 0.0039215689f * 31.0f);
   uint16_t prmb       = (uint8_t)(g_gdp.prim_color.b * 0.0039215689f * 31.0f);
   uint16_t prim16     = (uint16_t)((prmr << 11)|(prmg << 6)|(prmb << 1)|1);
   uint16_t *ptr_dst   = (uint16_t*)(gfx_info.RDRAM + gDP.colorImage.address);

   glide64_palettes();
   for (i = 0; i < 16; i++)
      ptr_dst[i^1] = (rdp.pal_8[i]&1) ? prim16 : env16;
}

static void colorimage_zbuffer_copy(uint32_t w0, uint32_t w1)
{
   unsigned x;
   uint16_t      ul_x = (uint16_t)((w1 & 0x00FFF000) >> 14);
   uint16_t      lr_x = (uint16_t)((w0 & 0x00FFF000) >> 14) + 1;
   uint16_t      ul_u = (uint16_t)((__RDP.w2 & 0xFFFF0000) >> 21) + 1;
   uint16_t     width = lr_x - ul_x;
   uint16_t  *ptr_src = ((uint16_t*)g_gdp.tmem)+ul_u;
   uint16_t  *ptr_dst = (uint16_t*)(gfx_info.RDRAM + gDP.colorImage.address);

   for (x = 0; x < width; x++)
   {
      uint16_t c = ptr_src[x];
      c = ((c << 8) & 0xFF00) | (c >> 8);
      ptr_dst[(ul_x+x)^1] = c;
   }
}

enum rdp_tex_rect_mode
{
   GSP_TEX_RECT = 0,
   GDP_TEX_RECT,
   HALF_TEX_RECT
};

static void rdp_getTexRectParams(uint32_t *w2, uint32_t *w3)
{
   enum rdp_tex_rect_mode texRectMode = GDP_TEX_RECT;
   uint32_t a, cmdHalf1, cmdHalf2;
   if (__RSP.bLLE)
   {
      *w2 = __RDP.w2;
      *w3 = __RDP.w3;
      return;
   }

   a = __RSP.PC[__RSP.PCi];
   cmdHalf1 = gfx_info.RDRAM[a+3];
   cmdHalf2 = gfx_info.RDRAM[a+11];
   a >>= 2;

   if (  (cmdHalf1 == 0xE1 && cmdHalf2 == 0xF1) || 
         (cmdHalf1 == 0xB4 && cmdHalf2 == 0xB3) || 
         (cmdHalf1 == 0xB3 && cmdHalf2 == 0xB2)
      )
   {
      texRectMode = GSP_TEX_RECT;
   }

   switch (texRectMode)
   {
      case GSP_TEX_RECT:
         //gSPTextureRectangle
         *w2 = ((uint32_t*)gfx_info.RDRAM)[a+1];
         __RSP.PC[__RSP.PCi] += 8;

         *w3 = ((uint32_t*)gfx_info.RDRAM)[a+3];
         __RSP.PC[__RSP.PCi] += 8;
         break;
      case GDP_TEX_RECT:
         //gDPTextureRectangle
         if (settings.hacks&hack_ASB ||
               settings.hacks & hack_Winback
               )
            *w2 = 0;
         else
            *w2 = ((uint32_t*)gfx_info.RDRAM)[a+0];

         if (settings.hacks & hack_Winback)
            *w3 = 0;
         else
            *w3 = ((uint32_t*)gfx_info.RDRAM)[a+1];
         __RSP.PC[__RSP.PCi] += 8;
         break;
      case HALF_TEX_RECT:
         break;
   }
}

/* A texture rectangle's coordinates along one of them, from its first one at
 * @_ul: @_size to the last pixel's, @_step a pixel, @_scale of the GPU's
 * pixels to one. @_wrap: the size of a texture that repeats, else 0 */
static void texrect_coords(float *_ul, float *_lr, float _size, float _step, float _scale, uint32_t _wrap, bool _point)
{
   const float c    = *_ul;
   const float edge = 0.5f * _step / _scale;

   *_ul = _point ? rdp_texrect_start(c, _step, _scale) : rdp_texrect_start_filtered(c, _step, _scale);
   *_lr = *_ul + _size + _step;
   if (_point || !_wrap)
      return;

   /* where the GPU's outermost pixels would weigh in the texture's other
    * side, which the RDP's do not: from the first texel's middle to the
    * last one's */
   if (c >= 0.0f && c + _size >= 0.0f && c <= (float)_wrap - 1.0f && c + _size <= (float)_wrap - 1.0f
         && (*_ul + edge < 0.5f || *_ul + edge > (float)_wrap - 0.5f
            || *_lr - edge < 0.5f || *_lr - edge > (float)_wrap - 0.5f))
   {
      *_ul = c + 0.5f;
      *_lr = c + 0.5f + _size;
   }
}

static void rdp_texrect(uint32_t w0, uint32_t w1)
{
   float ul_x, ul_y, lr_x, lr_y;
   int i;
   int32_t off_x_i, off_y_i;
   uint32_t prev_tile;
   int32_t tilenum;
   float Z, dsdx, dtdy, s_ul_x, s_lr_x, s_ul_y, s_lr_y, off_size_x, off_size_y;
   struct {
      float ul_u, ul_v, lr_u, lr_v;
   } texUV[2]; //struct for texture coordinates
   VERTEX *vptr = NULL, vstd[4];
   /* an RDP list has the command without the top bits */
   const bool flip = ((__RSP.w0 >> 24) & 0x3f) == (G_TEXRECTFLIP & 0x3f);
   const bool point = point_sampled();
   
   rdp_getTexRectParams(&__RDP.w2, &__RDP.w3);
   if (g_gdp.fb_size == G_IM_SIZ_8b)
      coverage_texrect(w0, w1, __RDP.w2, __RDP.w3);

   if ((settings.hacks&hack_Yoshi) && settings.ucode == ucode_S2DEX)
   {
      colorimage_yoshis_story_memrect(
            (uint16_t)((w1 & 0x00FFF000) >> 14),   /* ul_x */
            (uint16_t)((w1 & 0x00000FFF) >> 2),    /* ul_y */
            (uint16_t)((w0 & 0x00FFF000) >> 14),   /* lr_x */
            (uint16_t)((w0 & 0x00000FFF) >> 2),    /* lr_y */
            (uint16_t)((w1 & 0x07000000) >> 24)    /* tileno */
            );
      return;
   }

   /* (the game whose steps are not read has none) */
   if (rdp.skip_drawing || FBImages_Colorless() || (!fb_images_known && !FBImages_Wanted() && (gDP.colorImage.address == g_gdp.zb_address))
         || ((settings.hacks & hack_Winback) && __RDP.w3 == 0))
   {
      if ((settings.hacks&hack_PMario) && rdp.ci_status == CI_USELESS)
         colorimage_palette_modification();
      return;
   }

   if ((settings.ucode == ucode_PerfectDark) 
         && rdp.ci_count > 0 && (rdp.frame_buffers[rdp.ci_count-1].status == CI_ZCOPY))
   {
      colorimage_zbuffer_copy(w0, w1);
      LRDP("Depth buffer copied.\n");
      return;
   }

   if ((gDP.otherMode.l >> 16) == 0x3c18 && 
         rdp.cycle1 == 0x03ffffff && 
         rdp.cycle2 == 0x01ff1fff) //depth image based fog
   {
      if (!depth_buffer_fog)
         return;
      depth_buffer_fog = false;
      DrawDepthBufferFog();

      return;
   }

   // FRDP ("rdp.cycle1 %08lx, rdp.cycle2 %08lx\n", rdp.cycle1, rdp.cycle2);

   if (gDP.otherMode.cycleType == G_CYC_COPY)
   {
      ul_x = (int16_t)((w1 & 0x00FFF000) >> 14);
      ul_y = (int16_t)((w1 & 0x00000FFF) >> 2);
      lr_x = (int16_t)((w0 & 0x00FFF000) >> 14);
      lr_y = (int16_t)((w0 & 0x00000FFF) >> 2);
   }
   else
   {
      ul_x = _SHIFTR(w1, 12, 12) / 4.0f;
      ul_y = _SHIFTR(w1,  0, 12) / 4.0f;
      lr_x = _SHIFTR(w0, 12, 12) / 4.0f;
      lr_y = _SHIFTR(w0,  0, 12) / 4.0f;
   }

   if (ul_x >= lr_x)
   {
      FRDP("Wrong Texrect: ul_x: %f, lr_x: %f\n", ul_x, lr_x);
      return;
   }

   if (gDP.otherMode.cycleType > 1)
   {
      lr_x += 1.0f;
      lr_y += 1.0f;
   } else if (lr_y - ul_y < 1.0f)
      lr_y = ceilf(lr_y);

   if (settings.increase_texrect_edge)
   {
      if (floor(lr_x) != lr_x)
         lr_x = ceilf(lr_x);
      if (floor(lr_y) != lr_y)
         lr_y = ceilf(lr_y);
   }

   //*/
   // framebuffer workaround for Zelda: MM LOT
   if ((gDP.otherMode.l & 0xFFFF0000) == 0x0f5a0000)
      return;

   /*Gonetz*/
   //hack for Zelda MM. it removes black texrects which cover all geometry in "Link meets Zelda" cut scene
   if ((settings.hacks&hack_Zelda) && g_gdp.ti_address >= gDP.colorImage.address && g_gdp.ti_address < rdp.ci_end)
   {
      FRDP("Wrong Texrect. texaddr: %08lx, cimg: %08lx, cimg_end: %08lx\n", rdp.cur_cache[0]->addr, gDP.colorImage.address, gDP.colorImage.address + gDP.colorImage.width*gDP.colorImage.height*2);
      return;
   }

   //hack for Banjo2. it removes black texrects under Banjo
   if (settings.hacks&hack_Banjo2 && (!fb_hwfbe_enabled && ((rdp.cycle1 << 16) | (rdp.cycle2 & 0xFFFF)) == 0xFFFFFFFF && (gDP.otherMode.l & 0xFFFF0000) == 0x00500000))
      return;

   /*remove motion blur in night vision */
   if (
         (    settings.ucode == ucode_PerfectDark)
         && (rdp.maincimg[1].addr != rdp.maincimg[0].addr)
         && (g_gdp.ti_address >= rdp.maincimg[1].addr)
         && (g_gdp.ti_address < (rdp.maincimg[1].addr + gDP.colorImage.width * gDP.colorImage.height* g_gdp.fb_size))
      )
   {
      if (fb_emulation_enabled)
      {
         /* FRDP("Wrong Texrect. texaddr: %08lx, cimg: %08lx, cimg_end: %08lx\n",
          * g_gdp.ti_address, rdp.maincimg[1], rdp.maincimg[1] + gDP.colorImage.width * gDP.colorImage.height * g_gdp.fb_size); */
         if (rdp.ci_count > 0 && rdp.frame_buffers[rdp.ci_count-1].status == CI_COPY_SELF)
            return;
      }
   }

   tilenum        = (uint16_t)((w1 & 0x07000000) >> 24);

   rdp.texrecting = 1;

   prev_tile      = rdp.cur_tile;
   rdp.cur_tile   = tilenum;

   Z              = set_sprite_combine_mode ();

   rdp.texrecting = 0;

   if ((rdp.tex & 1) && !rdp.cur_cache[0])
   {
      rdp.cur_tile = prev_tile;
      return;
   }
   // ****
   // ** Texrect offset by Gugaman **
   //
   //integer representation of texture coordinate.
   //needed to detect and avoid overflow after shifting
   off_x_i = (int16_t)(__RDP.w2 >> 16);   /* signed */
   off_y_i = (int16_t)(__RDP.w2 & 0xFFFF);
   dsdx    = _FIXED2FLOAT((int16_t)((__RDP.w3 & 0xFFFF0000) >> 16), 10);
   dtdy    = _FIXED2FLOAT(((int16_t)(__RDP.w3 & 0x0000FFFF)), 10);

   if (gDP.otherMode.cycleType == G_CYC_COPY)
      dsdx /= 4.0f;

   s_ul_x = ul_x * rdp.scale_x + rdp.offset_x;
   s_lr_x = lr_x * rdp.scale_x + rdp.offset_x;
   s_ul_y = ul_y * rdp.scale_y + rdp.offset_y;
   s_lr_y = lr_y * rdp.scale_y + rdp.offset_y;

   if ( flip )
   {
      off_size_x = (lr_y - ul_y - 1) * dsdx;
      off_size_y = (lr_x - ul_x - 1) * dtdy;
   }
   else
   {
      off_size_x = (lr_x - ul_x - 1) * dsdx;
      off_size_y = (lr_y - ul_y - 1) * dtdy;
   }

   //calculate texture coordinates
   for (i = 0; i < 2; i++)
   {
      texUV[i].ul_u = texUV[i].ul_v = texUV[i].lr_u = texUV[i].lr_v = 0;

      if (rdp.cur_cache[i] && (rdp.tex & (i+1)))
      {
         unsigned tilenum = (rdp.cur_tile + i) & 7;
         float maxs       = 1;
         float maxt       = 1;
         float c_off;
         int x_i          = off_x_i;
         int y_i          = off_y_i;

         //shifting
         if (g_gdp.tile[tilenum].shift_s)
         {
            if (g_gdp.tile[tilenum].shift_s < 11)
            {
               x_i   = SIGN16(x_i);
               x_i >>= g_gdp.tile[tilenum].shift_s;
               maxs = 1.0f/(float)(1 << g_gdp.tile[tilenum].shift_s);
            }
            else
            {
               uint8_t iShift = (16 - g_gdp.tile[tilenum].shift_s);
               x_i <<= SIGN16(iShift);
               maxs = (float)(1 << iShift);
            }
         }

         if (g_gdp.tile[tilenum].shift_t)
         {
            if (g_gdp.tile[tilenum].shift_t < 11)
            {
               y_i   = SIGN16(y_i);
               y_i >>= g_gdp.tile[tilenum].shift_t;
               maxt = 1.0f/(float)(1 << g_gdp.tile[tilenum].shift_t);
            }
            else
            {
               uint8_t iShift = (16 - g_gdp.tile[tilenum].shift_t);
               y_i <<= SIGN16(iShift);
               maxt = (float)(1 << iShift);
            }
         }

         texUV[i].ul_u = x_i / 32.0f;
         texUV[i].ul_v = y_i / 32.0f;

         texUV[i].ul_u -= gDP.tiles[tilenum].fuls;
         texUV[i].ul_v -= gDP.tiles[tilenum].fult;

         texrect_coords(&texUV[i].ul_u, &texUV[i].lr_u, off_size_x * maxs, dsdx * maxs, flip ? rdp.scale_y : rdp.scale_x,
               g_gdp.tile[tilenum].mask_s && !g_gdp.tile[tilenum].cs && !g_gdp.tile[tilenum].ms ? rdp.cur_cache[i]->width : 0, point);
         texrect_coords(&texUV[i].ul_v, &texUV[i].lr_v, off_size_y * maxt, dtdy * maxt, flip ? rdp.scale_x : rdp.scale_y,
               g_gdp.tile[tilenum].mask_t && !g_gdp.tile[tilenum].ct && !g_gdp.tile[tilenum].mt ? rdp.cur_cache[i]->height : 0, point);

         /* one texel wide or high, scaled by 0: its middle */
         c_off         = rdp.cur_cache[i]->c_scl_x == 0.0f ? rdp.cur_cache[i]->c_off : 0.0f;
         texUV[i].ul_u = c_off + rdp.cur_cache[i]->c_scl_x * (texUV[i].ul_u + rdp.cur_cache[i]->start_s);
         texUV[i].lr_u = c_off + rdp.cur_cache[i]->c_scl_x * (texUV[i].lr_u + rdp.cur_cache[i]->start_s);
         c_off         = rdp.cur_cache[i]->c_scl_y == 0.0f ? rdp.cur_cache[i]->c_off_t : 0.0f;
         texUV[i].ul_v = c_off + rdp.cur_cache[i]->c_scl_y * (texUV[i].ul_v + rdp.cur_cache[i]->start_t);
         texUV[i].lr_v = c_off + rdp.cur_cache[i]->c_scl_y * (texUV[i].lr_v + rdp.cur_cache[i]->start_t);
      }
   }
   rdp.cur_tile = prev_tile;

   // ****

   FRDP (" scissor: (%d, %d) -> (%d, %d)\n", rdp.scissor.ul_x, rdp.scissor.ul_y, rdp.scissor.lr_x, rdp.scissor.lr_y);

   CCLIP2 (s_ul_x, s_lr_x, texUV[0].ul_u, texUV[0].lr_u, texUV[1].ul_u, texUV[1].lr_u, (float)rdp.scissor.ul_x, (float)rdp.scissor.lr_x);
   CCLIP2 (s_ul_y, s_lr_y, texUV[0].ul_v, texUV[0].lr_v, texUV[1].ul_v, texUV[1].lr_v, (float)rdp.scissor.ul_y, (float)rdp.scissor.lr_y);

   vstd[0].x        = s_ul_x;
   vstd[0].y        = s_ul_y;
   vstd[0].z        = Z;
   vstd[0].q        = 1.0f;
   vstd[0].b        = 0;
   vstd[0].g        = 0;
   vstd[0].r        = 0;
   vstd[0].a        = 0;
   vstd[0].coord[0] = 0;
   vstd[0].coord[1] = 0;
   vstd[0].coord[2] = 0;
   vstd[0].coord[3] = 0;
   vstd[0].f        = 255.0f;
   vstd[0].u[0]     = texUV[0].ul_u;
   vstd[0].u[1]     = texUV[1].ul_u;
   vstd[0].v[0]     = texUV[0].ul_v;
   vstd[0].v[1]     = texUV[1].ul_v;
   vstd[0].w        = 0.0f;
   vstd[0].flags    = 0;
   vstd[0].vec[0]   = 0.0f;
   vstd[0].vec[1]   = 0.0f;
   vstd[0].vec[2]   = 0.0f;
   vstd[0].sx       = 0.0f;
   vstd[0].sy       = 0.0f;
   vstd[0].sz       = 0.0f;
   vstd[0].x_w      = 0.0f;
   vstd[0].y_w      = 0.0f;
   vstd[0].z_w      = 0.0f;
   vstd[0].oow      = 0.0f;
   vstd[0].u_w[0]   = 0.0f;
   vstd[0].u_w[1]   = 0.0f;
   vstd[0].v_w[0]            = 0.0f;
   vstd[0].v_w[1]            = 0.0f;
   vstd[0].screen_translated = 0;
   vstd[0].uv_scaled         = 0;
   vstd[0].uv_calculated     = 0;
   vstd[0].ou                = 0.0f;
   vstd[0].ov                = 0.0f;
   vstd[0].scr_off           = 0;

   vstd[1].x = s_lr_x;
   vstd[1].y = s_ul_y;
   vstd[1].z = Z;
   vstd[1].q = 1.0f;
   vstd[1].b        = 0.0f;
   vstd[1].g        = 0.0f;
   vstd[1].r        = 0.0f;
   vstd[1].a        = 0.0f;
   vstd[1].coord[0] = 0;
   vstd[1].coord[1] = 0;
   vstd[1].coord[2] = 0;
   vstd[1].coord[3] = 0;
   vstd[1].f        = 255.0f;
   vstd[1].u[0]     = texUV[0].lr_u;
   vstd[1].u[1]     = texUV[1].lr_u;
   vstd[1].v[0]     = texUV[0].ul_v;
   vstd[1].v[1]     = texUV[1].ul_v;
   vstd[1].w        = 0.0f;
   vstd[1].flags    = 0;
   vstd[1].vec[0]   = 0.0f;
   vstd[1].vec[1]   = 0.0f;
   vstd[1].vec[2]   = 0.0f;
   vstd[1].sx       = 0.0f;
   vstd[1].sy       = 0.0f;
   vstd[1].sz       = 0.0f;
   vstd[1].x_w      = 0.0f;
   vstd[1].y_w      = 0.0f;
   vstd[1].z_w      = 0.0f;
   vstd[1].oow      = 0.0f;
   vstd[1].u_w[0]   = 0.0f;
   vstd[1].u_w[1]   = 0.0f;
   vstd[1].v_w[0]            = 0.0f;
   vstd[1].v_w[1]            = 0.0f;
   vstd[1].screen_translated = 0;
   vstd[1].uv_scaled         = 0;
   vstd[1].uv_calculated     = 0;
   vstd[1].ou                = 0.0f;
   vstd[1].ov                = 0.0f;
   vstd[1].scr_off           = 0;

   vstd[2].x = s_ul_x;
   vstd[2].y = s_lr_y;
   vstd[2].z = Z;
   vstd[2].q = 1.0f;
   vstd[2].b        = 0.0f;
   vstd[2].g        = 0.0f;
   vstd[2].r        = 0.0f;
   vstd[2].a        = 0.0f;
   vstd[2].coord[0] = 0;
   vstd[2].coord[1] = 0;
   vstd[2].coord[2] = 0;
   vstd[2].coord[3] = 0;
   vstd[2].f = 255.0f;
   vstd[2].u[0] = texUV[0].ul_u;
   vstd[2].v[0] = texUV[0].lr_v;
   vstd[2].u[1] = texUV[1].ul_u;
   vstd[2].v[1] = texUV[1].lr_v;
   vstd[2].w        = 0.0f;
   vstd[2].flags    = 0;
   vstd[2].vec[0]   = 0.0f;
   vstd[2].vec[1]   = 0.0f;
   vstd[2].vec[2]   = 0.0f;
   vstd[2].sx       = 0.0f;
   vstd[2].sy       = 0.0f;
   vstd[2].sz       = 0.0f;
   vstd[2].x_w      = 0.0f;
   vstd[2].y_w      = 0.0f;
   vstd[2].z_w      = 0.0f;
   vstd[2].oow      = 0.0f;
   vstd[2].u_w[0]   = 0.0f;
   vstd[2].u_w[1]   = 0.0f;
   vstd[2].v_w[0]            = 0.0f;
   vstd[2].v_w[1]            = 0.0f;
   vstd[2].screen_translated = 0;
   vstd[2].uv_scaled         = 0;
   vstd[2].uv_calculated     = 0;
   vstd[2].ou                = 0.0f;
   vstd[2].ov                = 0.0f;
   vstd[2].scr_off           = 0;

   vstd[3].x = s_lr_x;
   vstd[3].y = s_lr_y;
   vstd[3].z = Z;
   vstd[3].q = 1.0f;
   vstd[3].b        = 0.0f;
   vstd[3].g        = 0.0f;
   vstd[3].r        = 0.0f;
   vstd[3].a        = 0.0f;
   vstd[3].coord[0] = 0;
   vstd[3].coord[1] = 0;
   vstd[3].coord[2] = 0;
   vstd[3].coord[3] = 0;
   vstd[3].f = 255.0f;
   vstd[3].u[0] = texUV[0].lr_u;
   vstd[3].v[0] = texUV[0].lr_v;
   vstd[3].u[1] = texUV[1].lr_u;
   vstd[3].v[1] = texUV[1].lr_v;
   vstd[3].w        = 0.0f;
   vstd[3].flags    = 0;
   vstd[3].vec[0]   = 0.0f;
   vstd[3].vec[1]   = 0.0f;
   vstd[3].vec[2]   = 0.0f;
   vstd[3].sx       = 0.0f;
   vstd[3].sy       = 0.0f;
   vstd[3].sz       = 0.0f;
   vstd[3].x_w      = 0.0f;
   vstd[3].y_w      = 0.0f;
   vstd[3].z_w      = 0.0f;
   vstd[3].oow      = 0.0f;
   vstd[3].u_w[0]   = 0.0f;
   vstd[3].u_w[1]   = 0.0f;
   vstd[3].v_w[0]            = 0.0f;
   vstd[3].v_w[1]            = 0.0f;
   vstd[3].screen_translated = 0;
   vstd[3].uv_scaled         = 0;
   vstd[3].uv_calculated     = 0;
   vstd[3].ou                = 0.0f;
   vstd[3].ov                = 0.0f;
   vstd[3].scr_off           = 0;

   if ( flip )
   {
      vstd[1].u[0] = texUV[0].ul_u;
      vstd[1].v[0] = texUV[0].lr_v;
      vstd[1].u[1] = texUV[1].ul_u;
      vstd[1].v[1] = texUV[1].lr_v;

      vstd[2].u[0] = texUV[0].lr_u;
      vstd[2].v[0] = texUV[0].ul_v;
      vstd[2].u[1] = texUV[1].lr_u;
      vstd[2].v[1] = texUV[1].ul_v;
   }


   vptr = (VERTEX*)vstd;

   {
      ConvertCoordsConvert (vptr, 4);
      grDrawVertexArrayContiguous (GR_TRIANGLE_STRIP, 4, vptr);
   }
}

static void rdp_setscissor(uint32_t w0, uint32_t w1)
{
   gdp_set_scissor(w0, w1);

   /* clipper resolution is 320x240, scale based on computer resolution */
   /* TODO/FIXME - all these values are different from Angrylion's */
   gDPSetScissor(
         0,                                        /* mode */
         (uint32_t)(((w0 & 0x00FFF000) >> 14)),    /* ulx */
         (uint32_t)(((w0 & 0x00000FFF) >> 2)),     /* uly */
         (uint32_t)(((w1 & 0x00FFF000) >> 14)),    /* lrx */
         (uint32_t)(((w1 & 0x00000FFF) >> 2))      /* lry */
         );

   rdp.ci_upper_bound = g_gdp.__clip.yh;
   rdp.ci_lower_bound = g_gdp.__clip.yl;
   rdp.scissor_set    = true;

   if (gSP.viewport.vscale[0] == 0) //viewport is not set?
   {
      gSP.viewport.vscale[0] = (g_gdp.__clip.xl >> 1) * rdp.scale_x;
      gSP.viewport.vscale[1] = (g_gdp.__clip.yl >> 1) * -rdp.scale_y;
      gSP.viewport.vtrans[0] = gSP.viewport.vscale[0];
      gSP.viewport.vtrans[1] = -gSP.viewport.vscale[1];
      g_gdp.flags |= UPDATE_VIEWPORT;
   }
}

static void rdp_setothermode(uint32_t w0, uint32_t w1)
{
   gdp_set_other_modes(w0, w1);
   uc2_own.h = w0;
   uc2_own.l = w1;
   othermode_l_set(0xFFFFFFFF, w1);
   othermode_h_set(0xFFFFFFFF, w0 & 0x00FFFFFF);
}

void glide64_palettes(void)
{
   uint32_t p, i;

   if (!rdp.pal_8_changed)
      return;
   for (p = 0; p < 16; p++)
   {
      const uint8_t *from = (const uint8_t*)g_gdp.tmem + ((256 + (p << 4)) << 3);
      if (!(rdp.pal_8_changed & (1u << p)))
         continue;
      for (i = 0; i < 16; i++, from += 8)
         rdp.pal_8[(p << 4) + i] = (uint16_t)(from[0] << 8 | from[1]);
      rdp.pal_8_crc[p] = encoding_crc32( 0xFFFFFFFF, (const uint8_t*)&rdp.pal_8[(p << 4)], 32 );
   }
   gDP.paletteCRC256   = encoding_crc32( 0xFFFFFFFF, (const uint8_t*)rdp.pal_8_crc, 64 );
   rdp.pal_8_changed   = 0;
}

/* @count texels of an image of @image bits from @addr on, colors, into TMEM at
 * @tmem, for a tile of @size */
static void load_tlut(uint32_t addr, uint32_t image, uint32_t size, uint32_t tmem, uint32_t count)
{
   uint32_t changed;

   FBImages_Load(tmem, count, 0, 0, 0);
   changed = rdp_load_tlut(g_gdp.tmem, gfx_info.RDRAM, BMASK, addr, image, size, tmem, count);

   if (!changed)
      return;
   rdp.pal_8_changed |= changed;
   g_gdp.flags       |= UPDATE_TEXTURE;
}

/* @count colors from @start of the palettes on */
void load_palette (uint32_t addr, uint16_t start, uint16_t count)
{
   load_tlut(addr, G_IM_SIZ_16b, G_IM_SIZ_4b, 256 + (uint32_t)start, count);
}

static void rdp_loadtlut(uint32_t w0, uint32_t w1)
{
   const uint32_t tile  = (w1 >> 24) & 0x07;
   const uint32_t uls   = _SHIFTR(w0, 14, 10), ult = _SHIFTR(w0, 2, 10);
   const uint32_t count = (_SHIFTR(w1, 14, 10) - uls + 1) & 0xfff;

   load_tlut((g_gdp.ti_address & BMASK) + ((ult * g_gdp.ti_width + uls) << g_gdp.ti_size >> 1),
         g_gdp.ti_size, g_gdp.tile[tile].size, g_gdp.tile[tile].tmem, count);
}

/* the size a tile is given, or that of what is loaded through it */
static int tile_size(uint32_t w0, uint32_t w1)
{
   int tilenum               = gdp_set_tile_size_wrap(w0, w1);

   /* TODO - should get rid of this eventually */
   gDP.tiles[tilenum].fuls = _FIXED2FLOAT(g_gdp.tile[tilenum].sl, 2);
   gDP.tiles[tilenum].fult = _FIXED2FLOAT(g_gdp.tile[tilenum].tl, 2);

   /* TODO - Wrong values being used by Glide64  - unify this
    * later so that it uses the same values as Angrylion */
   glide64gDPSetTileSize(
         tilenum,                            /* tile */
         (((uint16_t)(w0 >> 14)) & 0x03ff),  /* uls  */   
         (((uint16_t)(w0 >> 2 )) & 0x03ff),  /* ult  */
         (((uint16_t)(w1 >> 14)) & 0x03ff),  /* lrs  */
         (((uint16_t)(w1 >> 2 )) & 0x03ff)   /* lrt  */
         );

   /* handle wrapping */
   if (g_gdp.tile[tilenum].sl < g_gdp.tile[tilenum].sh)
      g_gdp.tile[tilenum].sl += 0x400;
   if (g_gdp.tile[tilenum].tl < g_gdp.tile[tilenum].th)
      g_gdp.tile[tilenum].tl += 0x400;
   return tilenum;
}

static void rdp_settilesize(uint32_t w0, uint32_t w1)
{
   rdp.last_tile_size = tile_size(w0, w1);
}

static void rdp_loadblock(uint32_t w0, uint32_t w1)
{
   /* texels of the image, and no fractions of them */
   gDPLoadBlock(
         _SHIFTR(w1, 24, 3),     /* tile */ 
         _SHIFTR(w0, 12, 12),    /* ul_s */
         _SHIFTR(w0, 0, 12),     /* ul_t */
         _SHIFTR(w1, 12, 12),    /* lr_s */
         _SHIFTR(w1, 0, 12)      /* dxt */
         );
}

static void rdp_loadtile(uint32_t w0, uint32_t w1)
{
   glide64gDPLoadTile(
         (uint32_t)((w1 >> 24) & 0x07),      /* tile */
         (uint32_t)((w0 >> 14) & 0x03FF),    /* ul_s */
         (uint32_t)((w0 >> 2 ) & 0x03FF),    /* ul_t */
         (uint32_t)((w1 >> 14) & 0x03FF),    /* lr_s */
         (uint32_t)((w1 >> 2 ) & 0x03FF)     /* lr_t */
         );
   tile_size(w0, w1);
}

static void rdp_settile(uint32_t w0, uint32_t w1)
{
   rdp.last_tile = gdp_set_tile(w0, w1);
}

/* a rectangle in a mode that may draw coverage: its coverage, then it */
static RDPCVG_COLD void rdp_fillrect_coverage(uint32_t ul_x, uint32_t ul_y, uint32_t lr_x, uint32_t lr_y)
{
   coverage_fill((int32_t)ul_x, (int32_t)ul_y, (int32_t)lr_x, (int32_t)lr_y);
   glide64gDPFillRectangle(ul_x, ul_y, lr_x, lr_y);
}

static void rdp_fillrect(uint32_t w0, uint32_t w1)
{
   const unsigned cycle = gDP.otherMode.cycleType;
   const int aa = gDP.otherMode.AAEnable;
   const uint32_t ul_x = rdp_rect_start(_SHIFTR(w1, 12, 12), cycle, aa);
   const uint32_t ul_y = rdp_rect_start(_SHIFTR(w1, 0, 12), cycle, aa);
   const uint32_t lr_x = rdp_rect_end(_SHIFTR(w0, 12, 12), cycle, aa);
   const uint32_t lr_y = rdp_rect_end(_SHIFTR(w0, 0, 12), cycle, aa);

   /* nothing is in it */
   if (lr_x <= ul_x || lr_y <= ul_y)
      return;

   if (gDP.otherMode.cycleType == G_CYC_1CYCLE && RDPCVG_MAY_DRAW_COVERAGE(gDP.otherMode.l))
      rdp_fillrect_coverage(ul_x, ul_y, lr_x, lr_y);
   else
      glide64gDPFillRectangle(ul_x, ul_y, lr_x, lr_y);
}

static void rdp_setprimcolor(uint32_t w0, uint32_t w1)
{
   gdp_set_prim_color(w0, w1);
   /* TODO/FIXME - different value from the one Angrylion sets. */
   g_gdp.primitive_lod_min = (w0 >> 8) & 0xFF;
}

static void rdp_setcombine(uint32_t w0, uint32_t w1)
{
   gdp_set_combine(w0, w1);
   rdp.cycle1 = (g_gdp.combine.sub_a_rgb0 << 0) | (g_gdp.combine.sub_b_rgb0 << 4) | (g_gdp.combine.mul_rgb0 << 8) | (g_gdp.combine.add_rgb0 << 13) |
      (g_gdp.combine.sub_a_a0 << 16) | (g_gdp.combine.sub_b_a0 << 19)| (g_gdp.combine.mul_a0 << 22)| (g_gdp.combine.add_a0 << 25);
   rdp.cycle2 = (g_gdp.combine.sub_a_rgb1 << 0) | (g_gdp.combine.sub_b_rgb1 << 4) | (g_gdp.combine.mul_rgb1 << 8) | (g_gdp.combine.add_rgb1 << 13) |
      (g_gdp.combine.sub_a_a1 << 16)| (g_gdp.combine.sub_b_a1 << 19)| (g_gdp.combine.mul_a1 << 22)| (g_gdp.combine.add_a1 << 25);
}

static void rdp_settextureimage(uint32_t w0, uint32_t w1)
{
   gdp_set_texture_image(w0, w1);

   /* TODO/FIXME - all different values from the ones Angrylion sets. */
   glide64gDPSetTextureImage(
         _SHIFTR(w0, 21, 3),                 /* format */
         g_gdp.ti_size,                      /* size   */
         _SHIFTR(w0, 0, 12) + 1,             /* width */
         RSP_SegmentToPhysical(w1)           /* address */
         );

   if (gSP.DMAOffsets.tex_offset)
   {
      if (g_gdp.ti_format == G_IM_FMT_RGBA)
      {
         uint16_t * t               = (uint16_t*)(gfx_info.RDRAM + gSP.DMAOffsets.tex_offset);
         gSP.DMAOffsets.tex_shift   = t[gSP.DMAOffsets.tex_count ^ 1];
         g_gdp.ti_address          += gSP.DMAOffsets.tex_shift;
      }
      else
      {
         gSP.DMAOffsets.tex_offset  = 0;
         gSP.DMAOffsets.tex_shift   = 0;
         gSP.DMAOffsets.tex_count   = 0;
      }
   }

   rdp.s2dex_tex_loaded = true;

   if (rdp.ci_count > 0 && rdp.frame_buffers[rdp.ci_count-1].status == CI_COPY_SELF && (g_gdp.ti_address >= gDP.colorImage.address) && (g_gdp.ti_address < rdp.ci_end))
   {
      if (!rdp.fb_drawn)
      {
            CopyFrameBuffer();
         rdp.fb_drawn = true;
      }
   }
}

static void rdp_setdepthimage(uint32_t w0, uint32_t w1)
{
   gdp_set_mask_image(w0, w1);

   /* TODO/FIXME - different from Angrylion's value */
   g_gdp.zb_address = RSP_SegmentToPhysical(w1);

   rdp.zi_width = gDP.colorImage.width;
}

static void RestoreScale(void)
{
   rdp.scale_x        = rdp.scale_x_bak;
   rdp.scale_y        = rdp.scale_y_bak;
   gSP.viewport.vscale[0] *= rdp.scale_x;
   gSP.viewport.vscale[1] *= rdp.scale_y;
   gSP.viewport.vtrans[0] *= rdp.scale_x;
   gSP.viewport.vtrans[1] *= rdp.scale_y;

   g_gdp.flags       |= UPDATE_VIEWPORT | UPDATE_SCISSOR;
}

static void rdp_setcolorimage(uint32_t w0, uint32_t w1)
{
   const bool known = fb_images_known && rdp.num_of_ci < NUMTEXBUF;

   gdp_set_color_image(w0, w1);
   /* what is read back below is of the window */
   FBImages_Leave();

   if (known)
   {
      COLOR_IMAGE *cur_fb  = (COLOR_IMAGE*)&rdp.frame_buffers[rdp.ci_count];
      COLOR_IMAGE *prev_fb = (COLOR_IMAGE*)&rdp.frame_buffers[rdp.ci_count?rdp.ci_count-1:0];
      COLOR_IMAGE *next_fb = (COLOR_IMAGE*)&rdp.frame_buffers[rdp.ci_count+1];

      switch (cur_fb->status)
      {
         case CI_MAIN:
            if (rdp.ci_count == 0)
            {
               if (rdp.ci_status == CI_AUX) //for PPL
               {
                  float sx    = rdp.scale_x;
                  float sy    = rdp.scale_y;
                  rdp.scale_x = 1.0f;
                  rdp.scale_y = 1.0f;

                  CopyFrameBuffer();
                  rdp.scale_x = sx;
                  rdp.scale_y = sy;
               }
               {
                  if ((rdp.num_of_ci > 1) &&
                        (next_fb->status == CI_AUX) &&
                        (next_fb->width >= cur_fb->width))
                  {
                     rdp.scale_x = 1.0f;
                     rdp.scale_y = 1.0f;
                  }
               }
            }
            //else if (rdp.ci_status == CI_AUX && !rdp.copy_ci_index)
            // CloseTextureBuffer();

            rdp.skip_drawing = false;
            break;
         case CI_IMAGE:
            rdp.skip_drawing = false;
            break;
         case CI_COPY:
            if (!rdp.motionblur || (settings.frame_buffer&fb_motionblur))
            {
               if (cur_fb->width == gDP.colorImage.width)
               {
                  {
                     if (!rdp.fb_drawn || prev_fb->status == CI_COPY_SELF)
                     {
                        CopyFrameBuffer();
                        rdp.fb_drawn = true;
                     }
                     memcpy(gfx_info.RDRAM+cur_fb->addr,
                           gfx_info.RDRAM + gDP.colorImage.address,
                           (cur_fb->width*cur_fb->height)<<cur_fb->size>>1);
                  }
               }
            }
            else
               memset(gfx_info.RDRAM+cur_fb->addr, 0, cur_fb->width * cur_fb->height * g_gdp.fb_size);
            rdp.skip_drawing = true;
            break;
         case CI_AUX_COPY:
            rdp.skip_drawing = false;
            if (!rdp.fb_drawn)
            {
               CopyFrameBuffer();
               rdp.fb_drawn = true;
            }
            break;
         case CI_OLD_COPY:
            if (!rdp.motionblur || (settings.frame_buffer&fb_motionblur))
            {
               if (cur_fb->width == gDP.colorImage.width)
                  memcpy(gfx_info.RDRAM+cur_fb->addr,
                        gfx_info.RDRAM+rdp.maincimg[1].addr,
                        (cur_fb->width*cur_fb->height)<<cur_fb->size>>1);
               //rdp.skip_drawing = true;
            }
            else
               memset(gfx_info.RDRAM+cur_fb->addr, 0, (cur_fb->width*cur_fb->height) << g_gdp.fb_size >> 1);
            break;
            /*
               else if (rdp.frame_buffers[rdp.ci_count].status == ci_main_i)
               {
            // CopyFrameBuffer ();
            rdp.scale_x = rdp.scale_x_bak;
            rdp.scale_y = rdp.scale_y_bak;
            rdp.skip_drawing = false;
            }
            */
         case CI_AUX:
            rdp.skip_drawing = true;
            if (cur_fb->format == 0)
            {
               rdp.skip_drawing = false;
               if (rdp.ci_count == 0)
               {
                  // if (rdp.num_of_ci > 1)
                  // {
                  rdp.scale_x = 1.0f;
                  rdp.scale_y = 1.0f;
                  // }
               }
               else if (
                     (prev_fb->status == CI_MAIN) &&
                     (prev_fb->width == cur_fb->width)) // for Pokemon Stadium
                  CopyFrameBuffer();
            }
            cur_fb->status = CI_AUX;
            break;
         case CI_ZIMG:
            rdp.skip_drawing = true;
            break;
         case CI_ZCOPY:
            if (settings.ucode != ucode_PerfectDark)
               rdp.skip_drawing = true;
            break;
         case CI_USELESS:
            rdp.skip_drawing = true;
            break;
         case CI_COPY_SELF:
            rdp.skip_drawing = false;
            break;
         default:
            rdp.skip_drawing = false;
      }

      if ((rdp.ci_count > 0) && (prev_fb->status >= CI_AUX)) //for Pokemon Stadium
      {
         if (
               prev_fb->format == 0)
            CopyFrameBuffer();
         else if ((settings.hacks&hack_Knockout) && prev_fb->width < 100)
            CopyFrameBuffer();
      }
      if (cur_fb->status == CI_COPY)
      {
         if (!rdp.motionblur && (rdp.num_of_ci > rdp.ci_count+1) && (next_fb->status != CI_AUX))
            RestoreScale();
      }

      if (cur_fb->status == CI_AUX)
      {
         if (cur_fb->format == 0)
         {
            if ((settings.hacks & hack_PPL) && (rdp.scale_x < 1.1f))  //need to put current image back to frame buffer
               /* read from RDRAM where it is */
               grLfbWriteRegion((uint32_t)rdp.offset_x,
                     (uint32_t)rdp.offset_y,
                     cur_fb->width,
                     cur_fb->height,
                     cur_fb->width << 1,
                     gfx_info.RDRAM + cur_fb->addr);
         }
      }

      if ((cur_fb->status == CI_MAIN) && (rdp.ci_count > 0))
      {
         int i;
         int to_org_res = true;

         for (i = rdp.ci_count + 1; i < rdp.num_of_ci; i++)
         {
            if ((rdp.frame_buffers[i].status != CI_MAIN) && (rdp.frame_buffers[i].status != CI_IMAGE) && (rdp.frame_buffers[i].status != CI_ZIMG) && (rdp.frame_buffers[i].status != CI_ZCOPY))
            {
               to_org_res = false;
               break;
            }
         }

         if (to_org_res)
         {
            LRDP("return to original scale\n");
            rdp.scale_x = rdp.scale_x_bak;
            rdp.scale_y = rdp.scale_y_bak;
         }
      }
      rdp.ci_status = cur_fb->status;
      rdp.ci_count++;
   }

   rdp.ocimg              = gDP.colorImage.address;
   gDP.colorImage.address = RSP_SegmentToPhysical(w1);
   gDP.colorImage.width           = (w0 & 0xFFF) + 1;

   if (fb_images_known && rdp.ci_count > 0)
      gDP.colorImage.height = rdp.frame_buffers[rdp.ci_count-1].height;
   else if (gDP.colorImage.width == 32)
      gDP.colorImage.height = 32;
   else
      gDP.colorImage.height = g_gdp.__clip.yl;

   if (g_gdp.zb_address == gDP.colorImage.address)
   {
      rdp.zi_width = gDP.colorImage.width;
      // int zi_height = MIN((int)rdp.zi_width*3/4, (int)rdp.vi_height);
      // rdp.zi_words = rdp.zi_width * zi_height;
   }
   FBImages_Set(g_gdp.fb_format, g_gdp.fb_size, gDP.colorImage.width, gDP.colorImage.address,
         known, known && rdp.ci_status == CI_IMAGE);
   rdp.ci_end = gDP.colorImage.address + ((gDP.colorImage.width * gDP.colorImage.height) << g_gdp.fb_size >> 1);

   if (g_gdp.fb_format != G_IM_FMT_RGBA) //can't draw into non RGBA buffer
   {
      if (g_gdp.fb_format > 2)
         rdp.skip_drawing = true;
      return;
   }
   else
   {
      if (!fb_images_known)
         rdp.skip_drawing = false;
   }

   CI_SET = true;

   if (settings.swapmode > 0)
   {
      int viSwapOK;

      if (g_gdp.zb_address == gDP.colorImage.address)
         rdp.updatescreen = 1;

      viSwapOK = ((settings.swapmode == 2) && (rdp.vi_org_reg == *gfx_info.VI_ORIGIN_REG)) ? false : true;
      if (g_gdp.zb_address != gDP.colorImage.address && SwapOK && viSwapOK && list_first_image == gDP.colorImage.address)
      {
         if (swap_owed == GLIDE64_SWAP_NONE && rdp.ocimg != gDP.colorImage.address)
            swap_owed = GLIDE64_SWAP_OWED;
      }
      else if (g_gdp.zb_address != gDP.colorImage.address && SwapOK && viSwapOK
            && (rdp.ocimg != gDP.colorImage.address || (swap_owed == GLIDE64_SWAP_DUE && list_first_image == 0xffffffff)))
      {
         if (fb_images_known)
            rdp.maincimg[0] = rdp.frame_buffers[rdp.main_ci_index];
         else
         {
            rdp.maincimg[0].addr   = gDP.colorImage.address;
            rdp.maincimg[0].width  = gDP.colorImage.width;
            rdp.maincimg[0].height = gDP.colorImage.height;
            rdp.maincimg[0].size   = g_gdp.fb_size;
         }
         rdp.last_drawn_ci_addr = (settings.swapmode == 2) ? swapped_addr : rdp.maincimg[0].addr;
         swapped_addr = gDP.colorImage.address;
         newSwapBuffers();
         rdp.vi_org_reg = *gfx_info.VI_ORIGIN_REG;
         SwapOK = false;
      }
      if (list_first_image == 0xffffffff && g_gdp.zb_address != gDP.colorImage.address)
         list_first_image = gDP.colorImage.address;
   }
}

static void rsp_uc5_reserved0(uint32_t w0, uint32_t w1)
{
   glide64gSPSetDMATexOffset(w1);
}

/******************************************************************
Function: FrameBufferRead
Purpose:  This function is called to notify the dll that the
frame buffer memory is beening read at the given address.
DLL should copy content from its render buffer to the frame buffer
in N64 RDRAM
DLL is responsible to maintain its own frame buffer memory addr list
DLL should copy 4KB block content back to RDRAM frame buffer.
Emulator should not call this function again if other memory
is read within the same 4KB range
input:    addr          rdram address
val                     val
size            1 = uint8_t, 2 = uint16_t, 4 = uint32_t
output:   none
*******************************************************************/

void glide64FBRead(uint32_t addr)
{
  uint32_t a;
  if (cpu_fb_ignore)
    return;
  if (cpu_fb_write_called)
  {
    cpu_fb_ignore = true;
    cpu_fb_write = false;
    return;
  }
  cpu_fb_read_called = true;
  a = RSP_SegmentToPhysical(addr);

  if (!rdp.fb_drawn && (a >= gDP.colorImage.address) && (a < rdp.ci_end))
  {
    fbreads_back++;
    //if (fbreads_back > 2) //&& (gDP.colorImage.width <= 320))
    {
       CopyFrameBuffer();
      rdp.fb_drawn = true;
    }
  }
  if (!rdp.fb_drawn_front && (a >= rdp.maincimg[1].addr) && (a < rdp.maincimg[1].addr + gDP.colorImage.width * gDP.colorImage.height*2))
  {
    fbreads_front++;
    //if (fbreads_front > 2)//&& (gDP.colorImage.width <= 320))
    {
      uint32_t cimg = gDP.colorImage.address;
      gDP.colorImage.address = rdp.maincimg[1].addr;
      if (fb_images_known)
      {
        uint32_t h;
        gDP.colorImage.width = rdp.maincimg[1].width;
        rdp.ci_count = 0;
        h = rdp.frame_buffers[0].height;
        rdp.frame_buffers[0].height = rdp.maincimg[1].height;
        CopyFrameBuffer();
        rdp.frame_buffers[0].height = h;
      }
      else
      {
        CopyFrameBuffer();
      }
      gDP.colorImage.address = cimg;
      rdp.fb_drawn_front     = true;
    }
  }
}


/******************************************************************
Function: FrameBufferWrite
Purpose:  This function is called to notify the dll that the
frame buffer has been modified by CPU at the given address.
input:    addr          rdram address
val                     val
size            1 = uint8_t, 2 = uint16_t, 4 = uint32_t
output:   none
*******************************************************************/
void glide64FBWrite(uint32_t addr, uint32_t size)
{
  uint32_t a, shift_l, shift_r;

  if (cpu_fb_ignore)
    return;

  if (cpu_fb_read_called)
  {
    cpu_fb_ignore = true;
    cpu_fb_write  = false;
    return;
  }

  cpu_fb_write_called = true;
  a                   = RSP_SegmentToPhysical(addr);

  if (a < gDP.colorImage.address || a > rdp.ci_end)
    return;

  cpu_fb_write = true;
  shift_l      = (a - gDP.colorImage.address) >> 1;
  shift_r      = shift_l+2;

  part_framebuf.d_ul_x       = MIN(part_framebuf.d_ul_x, shift_l % gDP.colorImage.width);
  part_framebuf.d_ul_y       = MIN(part_framebuf.d_ul_y, shift_l / gDP.colorImage.width);
  part_framebuf.d_lr_x       = MAX(part_framebuf.d_lr_x, shift_r % gDP.colorImage.width);
  part_framebuf.d_lr_y       = MAX(part_framebuf.d_lr_y, shift_r / gDP.colorImage.width);
}


/************************************************************************
Function: glide64FBGetFrameBufferInfo
Purpose:  This function is called by the emulator core to retrieve frame
buffer information from the video plugin in order to be able
to notify the video plugin about CPU frame buffer read/write
operations

size:
= 1           byte
= 2           word (16 bit) <-- this is N64 default depth buffer format
= 4           dword (32 bit)

when frame buffer information is not available yet, set all values
in the FrameBufferInfo structure to 0

input:    FrameBufferInfo pinfo[6]
pinfo is pointed to a FrameBufferInfo structure which to be
filled in by this function
output:   Values are return in the FrameBufferInfo structure
Plugin can return up to 6 frame buffer info
************************************************************************/
///*
void glide64FBGetFrameBufferInfo(void *p)
{
   int i;
   FrameBufferInfo * pinfo = (FrameBufferInfo *)p;

   pinfo->addr   = 0;
   pinfo->size   = 0;
   pinfo->width  = 0;
   pinfo->height = 0;

   if (!(settings.frame_buffer&fb_get_info))
      return;

   if (fb_emulation_enabled)
   {
      int info_index;
      pinfo[0].addr   = rdp.maincimg[1].addr;
      pinfo[0].size   = rdp.maincimg[1].size;
      pinfo[0].width  = rdp.maincimg[1].width;
      pinfo[0].height = rdp.maincimg[1].height;
      info_index      = 1;

      for (i = 0; i < rdp.num_of_ci && info_index < 6; i++)
      {
         COLOR_IMAGE *cur_fb = (COLOR_IMAGE*)&rdp.frame_buffers[i];

         if (
                  cur_fb->status == CI_MAIN
               || cur_fb->status == CI_COPY_SELF
               || cur_fb->status == CI_OLD_COPY
            )
         {
            pinfo[info_index].addr   = cur_fb->addr;
            pinfo[info_index].size   = cur_fb->size;
            pinfo[info_index].width  = cur_fb->width;
            pinfo[info_index].height = cur_fb->height;
            info_index++;
         }
      }
   }
   else
   {
      pinfo[0].addr   = rdp.maincimg[0].addr;
      pinfo[0].size   = g_gdp.fb_size;
      pinfo[0].width  = gDP.colorImage.width;
      pinfo[0].height = gDP.colorImage.width*3/4;
      pinfo[1].addr   = rdp.maincimg[1].addr;
      pinfo[1].size   = g_gdp.fb_size;
      pinfo[1].width  = gDP.colorImage.width;
      pinfo[1].height = gDP.colorImage.width*3/4;
   }
}

#include "ucodeFB.h"

void DetectFrameBufferUsage(void)
{
   uint32_t ci, zi;
   int i, previous_ci_was_read, all_zimg;
   uint32_t dlist_start = *(uint32_t*)(gfx_info.DMEM+0xFF0);

   /* Do nothing if dlist is empty */
   if (dlist_start == 0)
      return;

   ci                   = gDP.colorImage.address;
   zi                   = g_gdp.zb_address;

   rdp.main_ci_last_tex_addr = 0;
   rdp.main_ci          = 0;
   rdp.main_ci_end      = 0;
   rdp.main_ci_bg       = 0;
   rdp.ci_count         = 0;
   fb_n_loads           = 0;
   rdp.main_ci_index    = 0;
   rdp.copy_ci_index    = 0;
   rdp.copy_zi_index    = 0;
   rdp.zimg_end         = 0;
   rdp.tmpzimg          = 0;
   rdp.motionblur       = false;
   previous_ci_was_read = rdp.read_previous_ci;
   rdp.read_previous_ci = false;
   rdp.read_whole_frame = false;
   rdp.swap_ci_index    = rdp.black_ci_index = -1;
   SwapOK               = true;

   // Start executing at the start of the display list
   __RSP.PCi            = 0;
   __RSP.PC[__RSP.PCi]  = dlist_start;
   __RSP.count          = -1;
   __RSP.halt           = 0;
   rdp.scale_x_bak      = rdp.scale_x;
   rdp.scale_y_bak      = rdp.scale_y;

   do
   {
      /* Get the address of the next command */
      uint32_t a = __RSP.PC[__RSP.PCi] & BMASK;

      /* Load the next command and its input */
      __RSP.w0   = ((uint32_t*)gfx_info.RDRAM)[a>>2];   // \ Current command, 64 bit
      __RSP.w1   = ((uint32_t*)gfx_info.RDRAM)[(a>>2)+1]; // /

      // Output the address before the command

      // Go to the next instruction
      __RSP.PC[__RSP.PCi] = (a+8) & BMASK;

      if (fb_table_of(settings.ucode) >= 0 && gfx_instruction_lite[fb_table_of(settings.ucode)][__RSP.w0 >> 24])
         gfx_instruction_lite[fb_table_of(settings.ucode)][__RSP.w0 >> 24](__RSP.w0, __RSP.w1);

      RSP_CheckDLCounter();
   }while (!__RSP.halt);

   SwapOK = true;

   if (rdp.ci_count > NUMTEXBUF) //overflow
   {
      gDP.colorImage.address = ci;
      g_gdp.zb_address       = zi;
      rdp.num_of_ci          = rdp.ci_count;
      rdp.scale_x            = rdp.scale_x_bak;
      rdp.scale_y            = rdp.scale_y_bak;
      return;
   }

   if (rdp.black_ci_index > 0 && rdp.black_ci_index < rdp.copy_ci_index)
      rdp.frame_buffers[rdp.black_ci_index].status = CI_MAIN;

   if ((rdp.ci_count-1) >= 0)
   {
      if (rdp.frame_buffers[rdp.ci_count-1].status == CI_UNKNOWN)
      {
         if (rdp.ci_count > 1)
            rdp.frame_buffers[rdp.ci_count-1].status = CI_AUX;
         else
            rdp.frame_buffers[rdp.ci_count-1].status = CI_MAIN;
      }
   }

   if ((rdp.ci_count > 0 && rdp.frame_buffers[rdp.ci_count-1].status == CI_AUX) &&
         (rdp.frame_buffers[rdp.main_ci_index].width < 320) &&
         (rdp.frame_buffers[rdp.ci_count-1].width > rdp.frame_buffers[rdp.main_ci_index].width))
   {
      for (i = 0; i < rdp.ci_count; i++)
      {
         if (rdp.frame_buffers[i].status == CI_MAIN)
            rdp.frame_buffers[i].status = CI_AUX;
         else if (rdp.frame_buffers[i].addr == rdp.frame_buffers[rdp.ci_count-1].addr)
            rdp.frame_buffers[i].status = CI_MAIN;
         //                        FRDP("rdp.frame_buffers[%d].status = %d\n", i, rdp.frame_buffers[i].status);
      }
      rdp.main_ci_index = rdp.ci_count-1;
   }

   all_zimg = true;
   for (i = 0; i < rdp.ci_count; i++)
   {
      if (rdp.frame_buffers[i].status != CI_ZIMG)
      {
         all_zimg = false;
         break;
      }
   }
   if (all_zimg)
   {
      for (i = 0; i < rdp.ci_count; i++)
         rdp.frame_buffers[i].status = CI_MAIN;
   }

#ifndef NDEBUG
   LRDP("detect fb final results: \n");
   for (i = 0; i < rdp.ci_count; i++)
   {
      FRDP("rdp.frame_buffers[%d].status = %s, addr: %08lx, height: %d\n", i, CIStatus[rdp.frame_buffers[i].status], rdp.frame_buffers[i].addr, rdp.frame_buffers[i].height);
   }
#endif

   /* Those narrower than the picture that the list draws with as it draws
    * them are textures of their own, neither drawn in the picture's corner
    * nor read back */
   for (i = 0; i < rdp.ci_count; i++)
   {
      COLOR_IMAGE *fb = &rdp.frame_buffers[i];
      if ((fb->status == CI_AUX || fb->status == CI_ZIMG || fb->status == CI_USELESS || fb->status == CI_UNKNOWN)
            && fb->height && fb->format == G_IM_FMT_RGBA && fb->size >= G_IM_SIZ_16b
            && fb->width < rdp.frame_buffers[rdp.main_ci_index].width && !(settings.hacks & hack_PPL)
            && fb_is_texture(fb))
         fb->status = CI_IMAGE;
   }

   gDP.colorImage.address = ci;
   g_gdp.zb_address       = zi;
   rdp.num_of_ci          = rdp.ci_count;

   if (rdp.read_previous_ci && previous_ci_was_read)
   {
      if (!fb_hwfbe_enabled || !rdp.copy_ci_index)
         rdp.motionblur = true;
   }
   if (rdp.motionblur || fb_hwfbe_enabled || (rdp.frame_buffers[rdp.copy_ci_index].status == CI_AUX_COPY))
   {
      rdp.scale_x = rdp.scale_x_bak;
      rdp.scale_y = rdp.scale_y_bak;
   }

   if ((rdp.read_previous_ci || previous_ci_was_read) && !rdp.copy_ci_index)
      rdp.read_whole_frame = true;
   if (rdp.read_whole_frame)
   {
      {
         if (rdp.motionblur)
         {
            if (settings.frame_buffer&fb_motionblur)
               CopyFrameBuffer();
            else
               memset(gfx_info.RDRAM + gDP.colorImage.address,
                     0,
                     gDP.colorImage.width * gDP.colorImage.height * g_gdp.fb_size);
         }
         else //if (ci_width == rdp.frame_buffers[rdp.main_ci_index].width)
         {
            if (rdp.maincimg[0].height > 65) //for 1080
            {
               uint32_t h;
               gDP.colorImage.address      = rdp.maincimg[0].addr;
               gDP.colorImage.width        = rdp.maincimg[0].width;
               rdp.ci_count                = 0;
               h                           = rdp.frame_buffers[0].height;
               rdp.frame_buffers[0].height = rdp.maincimg[0].height;

               CopyFrameBuffer();
               rdp.frame_buffers[0].height = h;
            }
            else //conker
            {
               CopyFrameBuffer();
            }
         }
      }
   }

   rdp.ci_count    = 0;
   rdp.maincimg[0] = rdp.frame_buffers[rdp.main_ci_index];
   //rdp.scale_x = rdp.scale_x_bak;
   //rdp.scale_y = rdp.scale_y_bak;
}

/* any of the eight: its opcode says what coefficients it has */
static void rdp_triangle(uint32_t w0, uint32_t w1)
{
   glide64gDPLLETriangle(__RDP.cmd);
}

static rdp_instr rdp_command_table[64] =
{
   /* 0x00 */
   gdp_no_op,          gdp_invalid,                  gdp_invalid,                  gdp_invalid,
   gdp_invalid,              gdp_invalid,                  gdp_invalid,                  gdp_invalid,
   rdp_triangle,       rdp_triangle,       rdp_triangle,       rdp_triangle,
   rdp_triangle,       rdp_triangle,       rdp_triangle,       rdp_triangle,
   /* 0x10 */
   gdp_invalid,              gdp_invalid,                  gdp_invalid,                  gdp_invalid,
   gdp_invalid,              gdp_invalid,                  gdp_invalid,                  gdp_invalid,
   gdp_invalid,              gdp_invalid,                  gdp_invalid,                  gdp_invalid,
   gdp_invalid,              gdp_invalid,                  gdp_invalid,                  gdp_invalid,
   /* 0x20 */
   gdp_invalid,              gdp_invalid,                  gdp_invalid,                  gdp_invalid,
   rdp_texrect,        rdp_texrect,            gdp_load_sync,           gdp_pipe_sync,
   gdp_tile_sync,       gdp_full_sync,           gdp_set_key_gb,           gdp_set_key_r,
   gdp_set_convert,    rdp_setscissor,         gdp_set_prim_depth,       rdp_setothermode,
   /* 0x30 */
   rdp_loadtlut,           gdp_invalid,                  rdp_settilesize,        rdp_loadblock,
   rdp_loadtile,           rdp_settile,            rdp_fillrect,           gdp_set_fill_color,
   gdp_set_fog_color,      gdp_set_blend_color,      rdp_setprimcolor,       gdp_set_env_color,
   rdp_setcombine,         rdp_settextureimage,    rdp_setdepthimage,      rdp_setcolorimage
};

static void rdphalf_1(uint32_t w0, uint32_t w1)
{
   if (RDP_Half1(w1))
      rdp_command_table[__RSP.cmd](__RSP.w0, __RSP.w1);
}

static void rdphalf_2(uint32_t w0, uint32_t w1)
{
}

static void rdphalf_cont(uint32_t w0, uint32_t w1)
{
}

/* At the first list of a frame. The others go on with what there is: one can
 * be of hundreds, over several vertical interrupts, and has one image to
 * swap. The other modes are the RDP's and last over all of them. */
static void glide64ProcessRDPList_restorestate(void)
{
   /* Set states */
   if (settings.swapmode > 0)
      SwapOK                      = true;
   rdp.updatescreen               = 1;
   list_first_image               = 0xffffffff;

   gSP.matrix.modelViewi          = 0; /* 0 matrices so far in stack */

   /* stack_size can be less then 32! Important for Silicon Vally. Thanks Orkin! */
   gSP.matrix.stackSize           = MIN(32, (*(uint32_t*)(gfx_info.DMEM+0x0FE4))>>6);

   if (gSP.matrix.stackSize == 0)
      gSP.matrix.stackSize        = 32;

   rdp.fb_drawn                   = false;
   rdp.fb_drawn_front             = false;
   g_gdp.flags                    = 0x7FFFFFFF;  /* All but clear cache */
   gSP.geometryMode               = 0;
   /* the other modes alone say whether an RDP triangle is tested */
   rdp.flags                     |= ZBUF_ENABLED;
   rdp.maincimg[1]                = rdp.maincimg[0];
   rdp.skip_drawing               = false;
   rdp.s2dex_tex_loaded           = false;
   rdp.bg_image_height            = 0xFFFF;
   fbreads_front = fbreads_back   = 0;
   gSP.fog.multiplier             = 0;
   gSP.fog.offset                 = 0;

   gSP.DMAOffsets.tex_offset  = 0;
   gSP.DMAOffsets.tex_count   = 0;
   cpu_fb_write         = false;
   cpu_fb_read_called   = false;
   cpu_fb_write_called  = false;
   cpu_fb_ignore        = false;
   part_framebuf.d_ul_x = 0xffff;
   part_framebuf.d_ul_y = 0xffff;
   part_framebuf.d_lr_x = 0;
   part_framebuf.d_lr_y = 0;
   depth_buffer_fog     = true;
}

/******************************************************************
Function: ProcessRDPList
Purpose:  This function is called when there is a Dlist to be
processed. (Low level GFX list)
input:    none
output:   none
*******************************************************************/
void glide64ProcessRDPList(void)
{
   if (!glide64_drawing_rdp_lists)
      rdp.scissor_set  = false;
   if (RDP_FrameBegins() || !glide64_drawing_rdp_lists)
      glide64ProcessRDPList_restorestate();
   glide64_drawing_rdp_lists = true;
   rdp.ci_count        = 0;
   rdp.num_of_ci       = 0;
   /* (there is drawing: the CPU's own is not looked for) */
   no_dlist            = false;
   update_screen_count = 0;
   /* (the VI can be off as a frame begins, and has no size then) */
   if (rdp.scissor_set)
   {
      /* the RDP's stays until it is set again */
      const uint32_t xh = g_gdp.__clip.xh, yh = g_gdp.__clip.yh;
      const uint32_t xl = g_gdp.__clip.xl, yl = g_gdp.__clip.yl;
      ChangeSize();
      gDPSetScissor(0, (float)xh, (float)yh, (float)xl, (float)yl);
   }
   else
      ChangeSize();
   if (RDP_ProcessList(rdp_command_table) && drawing_what_is_shown())
      rdp_drew_what_is_shown = true;
}
