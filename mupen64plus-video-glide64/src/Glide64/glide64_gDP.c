#include <stdint.h>

#include "glide64_gDP.h"
#include "../../../Graphics/RDP/rdp_triangle.h"
#include "Combine.h"
#include "Util.h"

#include "../../Graphics/RDP/gDP_state.h"
#include "../../Graphics/RDP/rdp_yuv.h"
#include "../../../Graphics/RSP/RSP_state.h"
#include "../../Graphics/rdp_coverage.h"


// STANDARD DRAWIMAGE - draws a 2d image based on the following structure

float set_sprite_combine_mode(void)
{
  float Z;
  if (((gDP.otherMode.h & RDP_CYCLE_TYPE) >> 20) == G_CYC_COPY)
  {
    rdp.tex           = 1;
    rdp.allow_combine = 0;
  }

  g_gdp.flags |= UPDATE_COMBINE;
  update ();

  rdp.allow_combine = 1;

  // set z buffer mode
  Z = 0.0f;
  if ((gDP.otherMode.l & 0x00000030) && (((gDP.otherMode.h & RDP_CYCLE_TYPE) >> 20) < G_CYC_COPY))
  {
    /* (not for Castlevania 64's display lists, which that was found to break) */
    if (gDP.otherMode.depthSource == G_ZS_PRIM && (__RSP.bLLE || !settings.rect_no_prim_depth))
      Z = g_gdp.prim_color.z & 0x7fff;
    FRDP ("prim_depth = %d, prim_dz = %d\n", g_gdp.prim_color.z, g_gdp.prim_color.dz);
    Z = ScaleZ(Z);

    if (gDP.otherMode.l & 0x00000400)
      grDepthBiasLevel(g_gdp.prim_color.dz);
  }

  grCullMode (GR_CULL_DISABLE);
  g_gdp.flags |= UPDATE_CULL_MODE;

  if (((gDP.otherMode.h & RDP_CYCLE_TYPE) >> 20) == G_CYC_COPY)
  {
    /* a texel's alpha is a bit, but to a frame buffer of 8 bits */
    const uint8_t reference = g_gdp.fb_size == G_IM_SIZ_8b ? (uint8_t)g_gdp.blend_color.a : 0x80;
    const bool compared     = (gDP.otherMode.l & 1) && reference;
    glide64_combine_texel(GR_TMU0, 0);
    grAlphaBlendFunction (GR_BLEND_ONE,
      GR_BLEND_ZERO,
      GR_BLEND_ZERO,
      GR_BLEND_ZERO);
    grAlphaTestFunction (compared ? GR_CMP_GEQUAL : GR_CMP_ALWAYS, reference, compared);
    g_gdp.flags |= UPDATE_ALPHA_COMPARE | UPDATE_COMBINE;
  }
  return Z;
}

/* How a texture's coordinates go from the RDP's texels to the ones it is
 * drawn by (as draw_tri_uv_calculation_update_shift) */
typedef struct lle_texture
{
   float shift[2], start[2], scale[2], offset;
} lle_texture;

static float lle_texture_shift(uint32_t shift)
{
   return shift > 10 ? (float)(1 << (16 - shift)) : 1.0f / (float)(1 << shift);
}

static void lle_texture_get(lle_texture *t, unsigned tile, unsigned index)
{
   t->shift[0] = lle_texture_shift(g_gdp.tile[tile].shift_s);
   t->shift[1] = lle_texture_shift(g_gdp.tile[tile].shift_t);
   t->start[0] = gDP.tiles[tile].fuls;
   t->start[1] = gDP.tiles[tile].fult;
   t->scale[0] = rdp.cur_cache[index]->c_scl_x;
   t->scale[1] = rdp.cur_cache[index]->c_scl_y;
   t->offset   = point_sampled() ? 0.0f : rdp.cur_cache[index]->c_off;
}

/* The triangle command @cmd, with the coefficients its opcode says it has */
void glide64gDPLLETriangle(const uint32_t *cmd)
{
   const uint32_t texture = cmd[0] >> 25 & 1;
   const bool persp       = gDP.otherMode.texturePersp != 0;
   const bool prim_depth  = gDP.otherMode.depthSource == G_ZS_PRIM;
   /* One without a depth is not tested and leaves none, as a display list's.
    * (The RDP takes its first two words for one, which overflows across it.) */
   const bool untested    = !(cmd[0] >> 24 & 1) && !prim_depth
         && (gDP.otherMode.depthCompare || gDP.otherMode.depthUpdate);
   rdp_tri_point points[RDP_TRI_POINTS];
   grVertex vtxbuf[RDP_TRI_POINTS];
   lle_texture tex[2];
   unsigned vn, k, i, textures = 0;
   float scale_x, scale_y, offset_x, offset_y, prim_z;
   int list;

   rdp.cur_tile = (cmd[0] >> 16) & 0x7;
   glide64_set_max_level((cmd[0] >> 19) & 0x7);

   vn = rdp_tri_points(cmd, persp, points, &list);
   if (vn < 3)
      return;

   if (untested)
   {
      rdp.flags   &= ~ZBUF_ENABLED;
      g_gdp.flags |= UPDATE_ZBUF_ENABLED;
   }

   update ();

   /* (which has set these) */
   scale_x  = rdp.scale_x;
   scale_y  = rdp.scale_y;
   offset_x = rdp.offset_x;
   offset_y = rdp.offset_y;
   prim_z   = prim_depth ? ScaleZ((float)(g_gdp.prim_color.z & 0x7fff)) : 0.0f;
   for (i = 0; i < 2; i++)
      if (rdp.tex >= i + 1 && rdp.cur_cache[i])
      {
         lle_texture_get(&tex[i], (rdp.cur_tile + i) & 7, i);
         textures |= 1 << i;
      }

   for (k = 0; k < vn; k++)
   {
      const rdp_tri_point *p = &points[k];
      grVertex *v = &vtxbuf[k];
      /* untextured, W is the RDP's default of 3.0, 1.0 added as ever */
      float w = persp ? (float)(4294901760.0 / (double)0x40000) : 1.0f, s = 0.0f, t = 0.0f;
      v->r = (uint8_t)RDP_TRI_SHADE(p->r);
      v->g = (uint8_t)RDP_TRI_SHADE(p->g);
      v->b = (uint8_t)RDP_TRI_SHADE(p->b);
      v->a = (uint8_t)RDP_TRI_SHADE(p->a);
      if (texture)
      {
         if (persp)
         {
            /* the vertex W is the RDP's own: the GPU's perspective then
             * gives the RDP's S/W and T/W between the vertices */
            s = (float)(p->s / p->w * 1024.0);
            t = (float)(p->t / p->w * 1024.0);
            w = (float)(4294901760.0 / p->w);
         }
         else
         {
            s = (float)(p->s / 2097152.0);
            t = (float)(p->t / 2097152.0);
         }
      }
      v->x       = (float)p->x * scale_x + offset_x;
      v->y       = (float)p->y * scale_y + offset_y;
      if (prim_depth)
         v->z    = prim_z;
      else
      {
         v->z    = (float)(p->z / 65536.0);
         /* below 0 scaled alike: put to 0 at a corner it would bend the plane */
         v->z    = v->z < 0.0f && !settings.n64_z_scale ? v->z * Z_SCALE : ScaleZ(v->z);
      }
      v->q       = 1.0f / w;

      /* (each texture in its own unit: rdp.t0 and rdp.t1) */
      for (i = 0; i < 2; i++)
      {
         const lle_texture *x = &tex[i];
         const bool on   = (textures >> i & 1) != 0;
         v->coord[2 * i]     = on ? ((s * x->shift[0] - x->start[0]) * x->scale[0] + x->offset) * v->q : s;
         v->coord[2 * i + 1] = on ? ((t * x->shift[1] - x->start[1]) * x->scale[1] + x->offset) * v->q : t;
      }
   }
   grCullMode(GR_CULL_DISABLE);
   grDrawVertices (list ? GR_TRIANGLES : GR_TRIANGLE_STRIP, vn, vtxbuf);
   if (untested)
   {
      rdp.flags   |= ZBUF_ENABLED;
      g_gdp.flags |= UPDATE_ZBUF_ENABLED;
   }
}

void glide64gDPSetTextureImage(int32_t fmt, int32_t siz,
   int32_t width, int32_t addr)
{
   g_gdp.ti_format  = fmt;
   g_gdp.ti_size    = siz;
   g_gdp.ti_address = addr;
   g_gdp.ti_width   = width;
}

void glide64gDPSetTile(
      uint32_t fmt,
      uint32_t siz,
      uint32_t line,
      uint32_t tmem,
      uint32_t tile,
      uint32_t palette,
      uint32_t cmt,
      uint32_t maskt,
      uint32_t shiftt,
      uint32_t cms,
      uint32_t masks,
      uint32_t shifts )
{
   g_gdp.tile[tile].format   = fmt;
   g_gdp.tile[tile].size     = siz;
   g_gdp.tile[tile].line     = line;
   g_gdp.tile[tile].tmem     = tmem;
   g_gdp.tile[tile].palette  = palette;
   g_gdp.tile[tile].ct       = 1;
   g_gdp.tile[tile].mt       = cmt;
   g_gdp.tile[tile].mask_t   = maskt;
   g_gdp.tile[tile].shift_t  = shiftt;
   g_gdp.tile[tile].cs       = 1;
   g_gdp.tile[tile].ms       = cms;
   g_gdp.tile[tile].mask_s   = masks;
   g_gdp.tile[tile].shift_s  = shifts;
}

void glide64gDPSetTileSize(uint32_t tile, uint32_t uls, uint32_t ult,
      uint32_t lrs, uint32_t lrt)
{
   g_gdp.tile[tile].sh = uls;
   g_gdp.tile[tile].th = ult;
   g_gdp.tile[tile].sl = lrs;
   g_gdp.tile[tile].tl = lrt;
}

void glide64gDPSetScissor( uint32_t mode, float ulx, float uly, float lrx, float lry )
{
   g_gdp.__clip.xh = (uint32_t)ulx;
   g_gdp.__clip.yh = (uint32_t)uly;
   g_gdp.__clip.xl = (uint32_t)lrx;
   g_gdp.__clip.yl = (uint32_t)lry;
}

void glide64gDPLoadBlock( uint32_t tile, uint32_t ul_s, uint32_t ul_t,
      uint32_t lr_s, uint32_t dxt )
{
   uint32_t _dxt, addr, off, cnt;
   uint8_t *dst;

   if (rdp.skip_drawing)
      return;

   if (gSP.DMAOffsets.tex_offset)
   {
      if (gSP.DMAOffsets.tex_shift % ((lr_s+1)<<3))
      {
         g_gdp.ti_address -= gSP.DMAOffsets.tex_shift;
         gSP.DMAOffsets.tex_offset = 0;
         gSP.DMAOffsets.tex_shift  = 0;
         gSP.DMAOffsets.tex_count  = 0;
      }
      else
         gSP.DMAOffsets.tex_count++;
   }

   rdp.addr[g_gdp.tile[tile].tmem] = g_gdp.ti_address;

   // ** DXT is used for swapping every other line
   /* double fdxt = (double)0x8000000F/(double)((uint32_t)(2047/(dxt-1))); // F for error
      uint32_t _dxt = (uint32_t)fdxt;*/

   // 0x00000800 -> 0x80000000 (so we can check the sign bit instead of the 11th bit)
   _dxt = dxt << 20;
   addr = RSP_SegmentToPhysical(g_gdp.ti_address);

   g_gdp.tile[tile].sh = ul_s;
   g_gdp.tile[tile].th = ul_t;
   g_gdp.tile[tile].sl = lr_s;

   rdp.timg.set_by = 0; /* load block */

   /* The RDP loads nothing where the right edge is before the left one.
    * No more is read than TMEM and RDRAM have. */
   if (lr_s < ul_s || addr > BMASK)
      return;
   if (lr_s - ul_s > 511)
      lr_s = ul_s + 511;

   if (addr+(lr_s<<3) > BMASK+1)
      lr_s = (BMASK-addr)>>3;
   if (lr_s < ul_s)
      return;

   /* angrylion's advice to use ul_s in texture image offset 
    * and cnt calculations.
    *
    * Helps to fix Vigilante 8 JPEG backgrounds and logos */
   off = g_gdp.ti_address + (ul_s << g_gdp.tile[tile].size >> 1);
   dst = ((uint8_t*)g_gdp.tmem) + (g_gdp.tile[tile].tmem<<3);
   cnt = lr_s-ul_s+1;
   if (g_gdp.tile[tile].size == 3)
      cnt <<= 1;

   if (((g_gdp.tile[tile].tmem + cnt) << 3) > sizeof(g_gdp.tmem))
   {
      //WriteLog(M64MSG_INFO, "rdp_loadblock wanted to write %u bytes after the end of tmem", ((g_gdp.tile[tile].tmem + cnt) << 3) - sizeof(g_gdp.tmem));
      cnt = (sizeof(g_gdp.tmem) >> 3) - (g_gdp.tile[tile].tmem);
   }
   if (off + (cnt << 3) > BMASK + 1)
      return;

   if (g_gdp.ti_size == G_IM_SIZ_32b)
      LoadBlock32b(tile, ul_s, ul_t, lr_s, dxt);
   else if (g_gdp.tile[tile].format == G_IM_FMT_YUV)
      rdp_yuv_load_block(g_gdp.tmem, gfx_info.RDRAM, BMASK, off, cnt,
            g_gdp.tile[tile].tmem, g_gdp.tile[tile].line, dxt);
   else
      loadBlock((uint32_t *)gfx_info.RDRAM, (uint32_t *)dst, off, _dxt, cnt);

   g_gdp.ti_address += cnt << 3;
   g_gdp.tile[tile].tl = ul_t + ((dxt*cnt)>>11);

   g_gdp.flags |= UPDATE_TEXTURE;
}

/* The texels of a tile load copied into TMEM */
static void load_tile_tmem(uint32_t tile, uint32_t ul_s, uint32_t ul_t, uint32_t width, uint32_t height)
{
   uint32_t offs;
   int line_n   = g_gdp.ti_width << g_gdp.tile[tile].size >> 1;
   offs   = ul_t * line_n;
   offs  += ul_s << g_gdp.tile[tile].size >> 1;
   offs  += g_gdp.ti_address;
   if (offs >= BMASK)
      return;

   if (g_gdp.ti_size == G_IM_SIZ_32b)
   {
      LoadTile32b(tile, ul_s, ul_t, width, height);
   }
   else if (g_gdp.tile[tile].format == G_IM_FMT_YUV)
      rdp_yuv_load_tile(g_gdp.tmem, gfx_info.RDRAM, BMASK, offs, line_n,
            g_gdp.tile[tile].tmem, g_gdp.tile[tile].line, width, height);
   else
   {
      uint8_t *dst, *end;
      uint32_t wid_64;

      wid_64 = g_gdp.tile[tile].line;

      /* A line is read as long as it is in TMEM, the last one too, which can
       * be longer than what is from one to the next in RDRAM */
      if (offs + (wid_64 << 3) > BMASK)
         return;
      if (line_n && height > (BMASK - offs - (wid_64 << 3)) / line_n + 1)
         height = (BMASK - offs - (wid_64 << 3)) / line_n + 1;
      if (height == 0)
         return;

      dst    = ((uint8_t*)g_gdp.tmem) + (g_gdp.tile[tile].tmem << 3);
      end    = ((uint8_t*)g_gdp.tmem) + 4096 - (wid_64<<3);
      loadTile((uint32_t *)gfx_info.RDRAM, (uint32_t *)dst, wid_64, height, line_n, offs, (uint32_t *)end);
   }
}

/* A load into a buffer drawn to nothing still fills TMEM: a texture
 * rectangle after it can copy the texels into RDRAM, which a game reads
 * (rdp_coverage.h) */
#if defined(__GNUC__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
static void load_tile_skipped(uint32_t tile, uint32_t ul_s, uint32_t ul_t,
      uint32_t lr_s, uint32_t lr_t)
{
   if (lr_s >= ul_s && lr_t >= ul_t)
      load_tile_tmem(tile, ul_s, ul_t, lr_s - ul_s + 1, lr_t - ul_t + 1);
}

void glide64gDPLoadTile(uint32_t tile, uint32_t ul_s, uint32_t ul_t,
      uint32_t lr_s, uint32_t lr_t)
{
   uint32_t height, width;

   if (rdp.skip_drawing)
   {
      load_tile_skipped(tile, ul_s, ul_t, lr_s, lr_t);
      return;
   }

   rdp.timg.set_by                 = 1; /* load tile */

   rdp.addr[g_gdp.tile[tile].tmem] = g_gdp.ti_address;

   if (lr_s < ul_s || lr_t < ul_t)
      return;

   if ((settings.hacks&hack_Tonic) && tile == 7)
      glide64gDPSetTileSize(
            0,          /* tile */
            ul_s,       /* ulx  */
            ul_t,       /* uly  */
            lr_s,       /* lrx  */
            lr_t        /* lry  */
            );

   height = lr_t - ul_t + 1; // get height
   width = lr_s - ul_s + 1;

#ifdef TEXTURE_FILTER
   LOAD_TILE_INFO &info = rdp.load_info[g_gdp.tile[tile].tmem];
   info.tile_ul_s       = ul_s;
   info.tile_ul_t       = ul_t;
   info.tile_width      = (g_gdp.tile[tile].ms ? MIN((uint16_t)width,   1 << g_gdp.tile[tile].ms) : (uint16_t)width);
   info.tile_height     = (g_gdp.tile[tile].mt ? MIN((uint16_t)height, 1 << g_gdp.tile[tile].mt) : (uint16_t)height);

   if (settings.hacks&hack_MK64) {
      if (info.tile_width%2)
         info.tile_width--;
      if (info.tile_height%2)
         info.tile_height--;
   }
   info.tex_width       = g_gdp.ti_width;
   info.tex_size        = g_gdp.ti_size;
#endif

   load_tile_tmem(tile, ul_s, ul_t, width, height);
}

void glide64gDPFillRectangle(uint32_t ul_x, uint32_t ul_y, uint32_t lr_x, uint32_t lr_y)
{
   int32_t s_ul_x, s_lr_x, s_ul_y, s_lr_y;
   int pd_multiplayer = (settings.ucode == 7)  /* ucode_PerfectDark */
      && (((gDP.otherMode.h & RDP_CYCLE_TYPE) >> 20) == 3)
      && (g_gdp.fill_color.total == 0xFFFCFFFC);

   if (
         (gDP.colorImage.address == g_gdp.zb_address) || 
         (fb_emulation_enabled && rdp.ci_count > 0 && rdp.frame_buffers[rdp.ci_count-1].status == CI_ZIMG) ||
         pd_multiplayer
      )
   {
      /* FillRect - cleared the depth buffer */

      {
         /* do not clear main depth buffer for aux depth buffers */
         if (!(settings.hacks&hack_Hyperbike) || gDP.colorImage.width > 64) 
         {
            update_scissor(false);
            grDepthMask (true);
            grColorMask (false, false);
            grBufferClear (0, 0, g_gdp.fill_color.total ? g_gdp.fill_color.total & 0xFFFF : 0xFFFF);
            grColorMask (true, true);
            g_gdp.flags |= UPDATE_ZBUF_ENABLED;
         }
         //if (settings.frame_buffer&fb_depth_clear)
         {
            uint32_t zi_width_in_dwords, *dst, x, y;
            ul_x = MIN(MAX(ul_x, g_gdp.__clip.xh),  g_gdp.__clip.xl);
            lr_x = MIN(MAX(lr_x, g_gdp.__clip.xh),  g_gdp.__clip.xl);
            ul_y = MIN(MAX(ul_y, g_gdp.__clip.yh),  g_gdp.__clip.yl);
            lr_y = MIN(MAX(lr_y, g_gdp.__clip.yh),  g_gdp.__clip.yl);
            zi_width_in_dwords = gDP.colorImage.width >> 1;
            ul_x >>= 1;
            lr_x >>= 1;
            dst = (uint32_t*)(gfx_info.RDRAM + gDP.colorImage.address);
            dst += ul_y * zi_width_in_dwords;
            for (y = ul_y; y < lr_y; y++)
            {
               for (x = ul_x; x < lr_x; x++)
                  dst[x] = g_gdp.fill_color.total;
               dst += zi_width_in_dwords;
            }
         }
      }
      return;
   }

   /* Fillrect skipped */
   if (rdp.skip_drawing)
      return;

   /* Update scissor */
   update_scissor(false);

   if (settings.decrease_fillrect_edge && ((gDP.otherMode.h & RDP_CYCLE_TYPE) >> 20) == 0)
   {
      lr_x--; lr_y--;
   }

   s_ul_x = (uint32_t)(ul_x * rdp.scale_x + rdp.offset_x);
   s_lr_x = (uint32_t)(lr_x * rdp.scale_x + rdp.offset_x);
   s_ul_y = (uint32_t)(ul_y * rdp.scale_y + rdp.offset_y);
   s_lr_y = (uint32_t)(lr_y * rdp.scale_y + rdp.offset_y);

   if (s_lr_x < 0)
      s_lr_x = 0;
   if (s_lr_y < 0)
      s_lr_y = 0;
   if ((uint32_t)s_ul_x > settings.res_x)
      s_ul_x = settings.res_x;
   if ((uint32_t)s_ul_y > settings.res_y)
      s_ul_y = settings.res_y;

   FRDP (" - %d, %d, %d, %d\n", s_ul_x, s_ul_y, s_lr_x, s_lr_y);

   {
      VERTEX v[4], vout[4];
      float Z = 0;

      if (((gDP.otherMode.h & RDP_CYCLE_TYPE) >> 20) != G_CYC_FILL)
         Z = set_sprite_combine_mode();

      // Draw the vertices
      v[0].x = (float)s_ul_x;
      v[0].y = (float)s_ul_y;
      v[0].z = Z;
      v[0].q = 1.0f;
      v[0].b        = 0;
      v[0].g        = 0;
      v[0].r        = 0;
      v[0].a        = 0;
      v[0].coord[0] = 0;
      v[0].coord[1] = 0;
      v[0].coord[2] = 0;
      v[0].coord[3] = 0;
      v[0].f        = 0.0f;
      v[0].u[0]     = 0.0f;
      v[0].u[1]     = 0.0f;
      v[0].v[0]     = 0.0f;
      v[0].v[1]     = 0.0f;
      v[0].w        = 0.0f;
      v[0].flags    = 0;
      v[0].vec[0]   = 0.0f;
      v[0].vec[1]   = 0.0f;
      v[0].vec[2]   = 0.0f;
      v[0].sx       = 0.0f;
      v[0].sy       = 0.0f;
      v[0].sz       = 0.0f;
      v[0].x_w      = 0.0f;
      v[0].y_w      = 0.0f;
      v[0].z_w      = 0.0f;
      v[0].oow      = 0.0f;
      v[0].u_w[0]   = 0.0f;
      v[0].u_w[1]   = 0.0f;
      v[0].v_w[0]            = 0.0f;
      v[0].v_w[1]            = 0.0f;
      v[0].not_zclipped      = 0;
      v[0].screen_translated = 0;
      v[0].uv_scaled         = 0;
      v[0].uv_calculated     = 0;
      v[0].ou                = 0.0f;
      v[0].ov                = 0.0f;
      v[0].number            = 0;
      v[0].scr_off           = 0;
      v[0].z_off             = 0;

      v[1].x = (float)s_lr_x;
      v[1].y = (float)s_ul_y;
      v[1].z = Z;
      v[1].q = 1.0f;
      v[1].b        = 0;
      v[1].g        = 0;
      v[1].r        = 0;
      v[1].a        = 0;
      v[1].coord[0] = 0;
      v[1].coord[1] = 0;
      v[1].coord[2] = 0;
      v[1].coord[3] = 0;
      v[1].f        = 0.0f;
      v[1].u[0]     = 0.0f;
      v[1].u[1]     = 0.0f;
      v[1].v[0]     = 0.0f;
      v[1].v[1]     = 0.0f;
      v[1].w        = 0.0f;
      v[1].flags    = 0;
      v[1].vec[0]   = 0.0f;
      v[1].vec[1]   = 0.0f;
      v[1].vec[2]   = 0.0f;
      v[1].sx       = 0.0f;
      v[1].sy       = 0.0f;
      v[1].sz       = 0.0f;
      v[1].x_w      = 0.0f;
      v[1].y_w      = 0.0f;
      v[1].z_w      = 0.0f;
      v[1].oow      = 0.0f;
      v[1].u_w[0]   = 0.0f;
      v[1].u_w[1]   = 0.0f;
      v[1].v_w[0]            = 0.0f;
      v[1].v_w[1]            = 0.0f;
      v[1].not_zclipped      = 0;
      v[1].screen_translated = 0;
      v[1].uv_scaled         = 0;
      v[1].uv_calculated     = 0;
      v[1].ou                = 0.0f;
      v[1].ov                = 0.0f;
      v[1].number            = 0;
      v[1].scr_off           = 0;
      v[1].z_off             = 0;

      v[2].x = (float)s_ul_x;
      v[2].y = (float)s_lr_y;
      v[2].z = Z;
      v[2].q = 1.0f;
      v[2].b        = 0;
      v[2].g        = 0;
      v[2].r        = 0;
      v[2].a        = 0;
      v[2].coord[0] = 0;
      v[2].coord[1] = 0;
      v[2].coord[2] = 0;
      v[2].coord[3] = 0;
      v[2].f        = 0.0f;
      v[2].u[0]     = 0.0f;
      v[2].u[1]     = 0.0f;
      v[2].v[0]     = 0.0f;
      v[2].v[1]     = 0.0f;
      v[2].w        = 0.0f;
      v[2].flags    = 0;
      v[2].vec[0]   = 0.0f;
      v[2].vec[1]   = 0.0f;
      v[2].vec[2]   = 0.0f;
      v[2].sx       = 0.0f;
      v[2].sy       = 0.0f;
      v[2].sz       = 0.0f;
      v[2].x_w      = 0.0f;
      v[2].y_w      = 0.0f;
      v[2].z_w      = 0.0f;
      v[2].oow      = 0.0f;
      v[2].u_w[0]   = 0.0f;
      v[2].u_w[1]   = 0.0f;
      v[2].v_w[0]            = 0.0f;
      v[2].v_w[1]            = 0.0f;
      v[2].not_zclipped      = 0;
      v[2].screen_translated = 0;
      v[2].uv_scaled         = 0;
      v[2].uv_calculated     = 0;
      v[2].ou                = 0.0f;
      v[2].ov                = 0.0f;
      v[2].number            = 0;
      v[2].scr_off           = 0;
      v[2].z_off             = 0;
      
      v[3].x = (float)s_lr_x;
      v[3].y = (float)s_lr_y;
      v[3].z = Z;
      v[3].q = 1.0f;
      v[3].b        = 0;
      v[3].g        = 0;
      v[3].r        = 0;
      v[3].a        = 0;
      v[3].coord[0] = 0;
      v[3].coord[1] = 0;
      v[3].coord[2] = 0;
      v[3].coord[3] = 0;
      v[3].f        = 0.0f;
      v[3].u[0]     = 0.0f;
      v[3].u[1]     = 0.0f;
      v[3].v[0]     = 0.0f;
      v[3].v[1]     = 0.0f;
      v[3].w        = 0.0f;
      v[3].flags    = 0;
      v[3].vec[0]   = 0.0f;
      v[3].vec[1]   = 0.0f;
      v[3].vec[2]   = 0.0f;
      v[3].sx       = 0.0f;
      v[3].sy       = 0.0f;
      v[3].sz       = 0.0f;
      v[3].x_w      = 0.0f;
      v[3].y_w      = 0.0f;
      v[3].z_w      = 0.0f;
      v[3].oow      = 0.0f;
      v[3].u_w[0]   = 0.0f;
      v[3].u_w[1]   = 0.0f;
      v[3].v_w[0]            = 0.0f;
      v[3].v_w[1]            = 0.0f;
      v[3].not_zclipped      = 0;
      v[3].screen_translated = 0;
      v[3].uv_scaled         = 0;
      v[3].uv_calculated     = 0;
      v[3].ou                = 0.0f;
      v[3].ov                = 0.0f;
      v[3].number            = 0;
      v[3].scr_off           = 0;
      v[3].z_off             = 0;

      if (((gDP.otherMode.h & RDP_CYCLE_TYPE) >> 20) == G_CYC_FILL)
      {
         uint32_t color = g_gdp.fill_color.total;

         if ((settings.hacks&hack_PMario) && rdp.ci_count > 0 && rdp.frame_buffers[rdp.ci_count-1].status == CI_AUX)
         {
            /* background of auxiliary frame buffers must have zero alpha.
             * make it black, set 0 alpha to black pixels on frame buffer read */
            color = 0;
         }
         else if (g_gdp.fb_size < G_IM_SIZ_32b)
         {
            color = ((color&1)?0xFF:0) |
               ((uint32_t)((float)((color&0xF800) >> 11) / 31.0f * 255.0f) << 24) |
               ((uint32_t)((float)((color&0x07C0) >> 6) / 31.0f * 255.0f) << 16) |
               ((uint32_t)((float)((color&0x003E) >> 1) / 31.0f * 255.0f) << 8);
         }

         glide64_combine_constant(color);

         grAlphaBlendFunction (GR_BLEND_ONE, GR_BLEND_ZERO, GR_BLEND_ONE, GR_BLEND_ZERO);

         grAlphaTestFunction (GR_CMP_ALWAYS, 0x00, 0);
         grStippleMode(GR_STIPPLE_DISABLE);

         grCullMode(GR_CULL_DISABLE);
         grDepthBufferFunction (GR_CMP_ALWAYS);
         grDepthMask (false);

         g_gdp.flags |= UPDATE_COMBINE | UPDATE_CULL_MODE | UPDATE_ZBUF_ENABLED;
      }
      else
      {
         /* (Bomberman 64's blend mode by the fog alpha: CombineBlender) */
      }

      vout[0] = v[0];
      vout[1] = v[2];
      vout[2] = v[1];
      vout[3] = v[3];

      grDrawVertexArrayContiguous(GR_TRIANGLE_STRIP, 4, &vout[0]);
   }
}
