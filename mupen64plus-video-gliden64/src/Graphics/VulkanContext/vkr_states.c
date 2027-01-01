/* The states generic pipelines are built for: see vkr_states.h. C89. */
#include <string.h>

#include "vk_renderer.h"
#include "vkr_states.h"

/* gli_blend_mode()'s, and off, the first. Those that are the legacy blender's
 * are the shadow map's too. */
#define STATE_BLENDS 18
static const unsigned char blends[STATE_BLENDS][3] =
{
   { VKR_BLEND_ZERO, VKR_BLEND_ZERO, 1 },
   { VKR_BLEND_SRC_ALPHA, VKR_BLEND_INV_SRC_ALPHA, 1 },
   { VKR_BLEND_ONE, VKR_BLEND_INV_SRC_ALPHA, 0 },
   { VKR_BLEND_ONE, VKR_BLEND_ONE, 1 },
   { VKR_BLEND_ZERO, VKR_BLEND_ONE, 1 },
   { VKR_BLEND_ONE, VKR_BLEND_SRC_ALPHA, 1 },
   { VKR_BLEND_ONE, VKR_BLEND_DST_ALPHA, 0 },
   { VKR_BLEND_ONE, VKR_BLEND_CONST_ALPHA, 0 },
   { VKR_BLEND_ONE, VKR_BLEND_INV_CONST_ALPHA, 0 },
   { VKR_BLEND_DST_ALPHA, VKR_BLEND_ZERO, 0 },
   { VKR_BLEND_DST_ALPHA, VKR_BLEND_SRC_ALPHA, 0 },
   { VKR_BLEND_DST_ALPHA, VKR_BLEND_CONST_ALPHA, 0 },
   { VKR_BLEND_ZERO, VKR_BLEND_INV_SRC_ALPHA, 1 },
   { VKR_BLEND_SRC_ALPHA, VKR_BLEND_ONE, 1 },
   { VKR_BLEND_SRC_ALPHA, VKR_BLEND_DST_ALPHA, 1 },
   { VKR_BLEND_INV_SRC_ALPHA, VKR_BLEND_SRC_ALPHA, 1 },
   { VKR_BLEND_ZERO, VKR_BLEND_SRC_ALPHA, 0 },
   { VKR_BLEND_ZERO, VKR_BLEND_CONST_ALPHA, 0 }
};

/* gli_drawer_depth_state()'s: test, write, compare, bias. The biased ones are
 * the last: decals', and a depth the shader gives with the bias as it was
 * left. */
#define STATE_DEPTHS   6
#define STATE_BIASED   3
static const unsigned char depths[STATE_DEPTHS + STATE_BIASED][4] =
{
   { 0, 0, 0, 0 },
   { 1, 1, VKR_CMP_LESS, 0 },   { 1, 1, VKR_CMP_LEQUAL, 0 }, { 1, 1, VKR_CMP_ALWAYS, 0 },
   { 1, 0, VKR_CMP_LESS, 0 },   { 1, 0, VKR_CMP_LEQUAL, 0 },
   { 1, 1, VKR_CMP_LEQUAL, 1 }, { 1, 0, VKR_CMP_LEQUAL, 1 }, { 1, 1, VKR_CMP_ALWAYS, 1 }
};

void vkr_blend_plain(int mono, unsigned *on, unsigned *src, unsigned *dst, unsigned *src_a, unsigned *dst_a)
{
   if (*on && mono)
   {
      if (*src == VKR_BLEND_DST_ALPHA)
         *src = VKR_BLEND_ONE;
      if (*dst == VKR_BLEND_DST_ALPHA)
         *dst = VKR_BLEND_ONE;
      *src_a = *src;
      *dst_a = *dst;
   }
   if (!*on || (*src == VKR_BLEND_ONE && *dst == VKR_BLEND_ZERO && *src_a == VKR_BLEND_ONE && *dst_a == VKR_BLEND_ZERO))
      *on = *src = *dst = *src_a = *dst_a = 0;
}

void vkr_depth_plain(unsigned *test, unsigned *write, unsigned *cmp)
{
   if (!*write && *cmp == VKR_CMP_ALWAYS)
      *test = 0;
   if (!*test)
      *write = *cmp = 0;
}

const unsigned char vkr_specials[VKR_FS_COUNT][2] =
{
   { VKR_VS_SPECIAL, VKR_FS_SHADOW_MAP },
   { VKR_VS_SPECIAL, VKR_FS_TEXRECT_DRAW },
   { VKR_VS_SPECIAL, VKR_FS_TEXRECT_CLEAR },
   { VKR_VS_SPECIAL, VKR_FS_TEXRECT_COPY },
   { VKR_VS_SPECIAL, VKR_FS_GAMMA },
   { VKR_VS_FXAA, VKR_FS_FXAA }
};

int vkr_draw_target_at(unsigned at, int msaa, vkr_draw_target_t *t)
{
   /* with multisampling every depth buffer is multisampled (DepthBuffer.c):
    * what is not is the window and what is resolved into */
   if (at >= (msaa ? 6u : 4u))
      return 0;
   t->mono  = (uint8_t)(at & 1);
   t->depth = (uint8_t)(msaa ? at >= 4 : at >= 2);
   t->ms    = (uint8_t)(msaa && at >= 2);
   return 1;
}

int vkr_draw_state_at(unsigned at, unsigned keys, int draws, const vkr_draw_target_t *t, vkr_draw_state_t *s)
{
   const unsigned shapes = draws == VKR_DRAWS_GENERIC ? 1u + (keys & VKR_KEYS_RECTS ? 1u : 0u) + (keys & VKR_KEYS_LINES ? 1u : 0u) : 1u;
   const unsigned n_blend = keys & VKR_KEYS_BLEND && draws != VKR_DRAWS_COPIES ? STATE_BLENDS : 1;
   const unsigned n_depth = !(keys & VKR_KEYS_DEPTH) || !t->depth || draws == VKR_DRAWS_COPIES ? 1
      : STATE_DEPTHS + (keys & VKR_KEYS_BIAS ? STATE_BIASED : 0);
   unsigned shape, b, d;

   memset(s, 0, sizeof(*s));
   for (shape = 0; shape < shapes; shape++)
      for (b = 0; b < n_blend; b++)
      {
         unsigned on = b != 0, src = blends[b][0], dst = blends[b][1], src_a = src, dst_a = dst;
         if (draws == VKR_DRAWS_SHADOW && !blends[b][2])
            continue;
         vkr_blend_plain(t->mono, &on, &src, &dst, &src_a, &dst_a);
         if (t->mono)
         {
            /* (once: another may be plainly the same) */
            unsigned k;
            for (k = 0; k < b; k++)
            {
               unsigned on2 = k != 0, src2 = blends[k][0], dst2 = blends[k][1], a2 = src2, b2 = dst2;
               if (draws == VKR_DRAWS_SHADOW && !blends[k][2])
                  continue;
               vkr_blend_plain(1, &on2, &src2, &dst2, &a2, &b2);
               if (on == on2 && src == src2 && dst == dst2)
                  break;
            }
            if (k < b)
               continue;
         }
         if (at >= n_depth)
         {
            at -= n_depth;
            continue;
         }
         d = at;
         s->blend       = (uint8_t)on;
         s->src         = (uint8_t)src;
         s->dst         = (uint8_t)dst;
         s->depth_test  = depths[d][0];
         s->depth_write = depths[d][1];
         s->depth_cmp   = depths[d][2];
         s->bias        = depths[d][3];
         s->shape       = (uint8_t)(draws != VKR_DRAWS_GENERIC || (shape == 1 && keys & VKR_KEYS_RECTS) ? VKR_SHAPE_RECTS
               : shape ? VKR_SHAPE_LINES : VKR_SHAPE_TRIANGLES);
         return 1;
      }
   return 0;
}
