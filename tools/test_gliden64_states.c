/* test_gliden64_states -- every state a draw can be in has its pipeline.
 *
 * The backends of GLideN64's renderer build their generic pipelines at
 * load, for the states of vkr_states.h: a draw in one that is not there
 * would be left out of the picture until it was built, and one that no draw
 * is in makes the start longer. Here BlendMode.c and DrawerStates.c, which
 * make those states of the RDP's modes, are run over every mode the RDP can
 * be set to, and what comes of them together, with what the rest of
 * GLideN64 sets by hand, has to be the list: all of it and no more, no state
 * twice.
 *
 * C89. */
#include <stdio.h>
#include <string.h>

#include "Types.h"
#include "GBI.h"
#include "gDP.h"
#include "gSP.h"
#include "Config.h"
#include "gli_blend.h"
#include "gli_drawer.h"
#include "Graphics/VulkanContext/vk_renderer.h"
#include "Graphics/VulkanContext/vkr_states.h"

Config config;
gDPInfo gDP;
gSPInfo gSP;
const MicrocodeInfo *gli_GBI;
f32 gli_prim_depth_clip(void) { return gDP.primDepth.z; }

static int failures;

/* what the RDP's modes come to in each cycle type: blending as
 * on, src, dst; the depth as test, write, compare, bias */
#define MOST 64
static uint8_t blend_of[4][2][MOST][3], depth_of[4][MOST][4];
static unsigned n_blend[4][2], n_depth[4];

static void note(uint8_t *list, unsigned *n, const uint8_t *v, unsigned size)
{
   unsigned i;
   for (i = 0; i < *n; i++)
      if (!memcmp(list + i * size, v, size))
         return;
   if (*n < MOST)
      memcpy(list + (*n)++ * size, v, size);
}

/* The list of @keys, @draws and @t against @want: the states that come */
static unsigned hold(const char *what, unsigned keys, int draws, const vkr_draw_target_t *t, const vkr_draw_state_t *want,
      unsigned n)
{
   static uint8_t met[4096];
   vkr_draw_state_t d;
   unsigned at, i;
   memset(met, 0, sizeof(met));
   for (at = 0; vkr_draw_state_at(at, keys, draws, t, &d); at++)
   {
      const uint8_t shape = d.shape;
      if (keys & VKR_KEYS_RECTS || shape == VKR_SHAPE_LINES)
         continue; /* (by the count) */
      d.shape = 0;
      for (i = 0; i < n && memcmp(&want[i], &d, sizeof(d)); i++)
         ;
      if (i < n && !met[i])
      {
         met[i] = 1;
         continue;
      }
      if (failures++ < 20)
         printf("FAIL %s: blend %d (%d, %d), depth %d write %d compare %d bias %d %s\n", what, d.blend, d.src, d.dst,
               d.depth_test, d.depth_write, d.depth_cmp, d.bias, i < n ? "is there twice" : "is drawn by nothing");
   }
   for (i = 0; !(keys & (VKR_KEYS_RECTS | VKR_KEYS_LINES)) && i < n; i++)
      if (!met[i] && failures++ < 20)
         printf("FAIL %s: blend %d (%d, %d), depth %d write %d compare %d bias %d has no pipeline\n", what, want[i].blend,
               want[i].src, want[i].dst, want[i].depth_test, want[i].depth_write, want[i].depth_cmp, want[i].bias);
   return at;
}

/* one state more that comes, as a pipeline's key has it */
static unsigned add(vkr_draw_state_t *want, unsigned n, const uint8_t *b, const uint8_t *z, unsigned keys,
      const vkr_draw_target_t *t)
{
   vkr_draw_state_t s;
   unsigned on = b[0], src = b[1], dst = b[2], src_a = b[1], dst_a = b[2], test = z[0], write = z[1], cmp = z[2], i;
   vkr_blend_plain(t->mono, &on, &src, &dst, &src_a, &dst_a);
   if (!t->depth || !(keys & VKR_KEYS_DEPTH))
      test = 0;
   vkr_depth_plain(&test, &write, &cmp);
   memset(&s, 0, sizeof(s));
   if (keys & VKR_KEYS_BLEND)
   {
      s.blend = (uint8_t)on;
      s.src   = (uint8_t)src;
      s.dst   = (uint8_t)dst;
   }
   s.depth_test  = (uint8_t)test;
   s.depth_write = (uint8_t)write;
   s.depth_cmp   = (uint8_t)cmp;
   s.bias        = (uint8_t)(test && keys & VKR_KEYS_BIAS ? z[3] : 0);
   for (i = 0; i < n; i++)
      if (!memcmp(&want[i], &s, sizeof(s)))
         return n;
   want[n] = s;
   return n + 1;
}

static uint8_t factor(u8 f)
{
   switch (f)
   {
      case GLI_BF_ONE: return VKR_BLEND_ONE;
      case GLI_BF_SRC_ALPHA: return VKR_BLEND_SRC_ALPHA;
      case GLI_BF_ONE_MINUS_SRC_ALPHA: return VKR_BLEND_INV_SRC_ALPHA;
      case GLI_BF_DST_ALPHA: return VKR_BLEND_DST_ALPHA;
      case GLI_BF_CONSTANT_ALPHA: return VKR_BLEND_CONST_ALPHA;
      case GLI_BF_ONE_MINUS_CONSTANT_ALPHA: return VKR_BLEND_INV_CONST_ALPHA;
      default: break;
   }
   return VKR_BLEND_ZERO;
}

int main(void)
{
   static const uint8_t compares[3] = { VKR_CMP_LESS, VKR_CMP_LEQUAL, VKR_CMP_ALWAYS };
   static const uint8_t untested[4] = { 0, 0, VKR_CMP_LEQUAL, 0 };
   static const uint8_t given[2][4] = { { 1, 1, VKR_CMP_ALWAYS, 0 }, { 1, 1, VKR_CMP_ALWAYS, 1 } };
   static const char *const drawn[3] = { "generic", "shadow map", "copies" };
   static MicrocodeInfo gbi;
   static vkr_draw_state_t want[4096];
   unsigned mode, low, cycle, option, k, target, pipes[2];
   vkr_draw_target_t t;

   gli_GBI = &gbi;

   /* the blender: its sixteen bits of muxes, force blend, coverage and
    * alpha bits, each cycle type, each hack and option it asks for */
   for (option = 0; option < 16; option++)
      for (cycle = 0; cycle < 4; cycle++)
         for (low = 0; low < 16; low++)
            for (mode = 0; mode < 0x10000; mode++)
            {
               gli_blend_state b;
               uint8_t v[3];
               memset(&gDP.otherMode, 0, sizeof(gDP.otherMode));
               gDP.otherMode.l = mode << 16 | (low & 7) << 12 | (low >> 3) << 7;
               gDP.otherMode.h = cycle << 20;
               config.generalEmulation.enableLegacyBlending = option >> 1 & 1;
               config.generalEmulation.hacks = option & 4 ? hack_TonyHawk : 0;
               gli_blend_mode(option & 1, option >> 3 & 1, &b);
               v[0] = b.enable;
               v[1] = factor(b.src);
               v[2] = factor(b.dst);
               note(&blend_of[cycle][0][0][0], &n_blend[cycle][0], v, 3);
               /* (what the shadow map is drawn with, always the legacy one) */
               if (option & 1)
                  note(&blend_of[cycle][1][0][0], &n_blend[cycle][1], v, 3);
            }

   /* the depth, of its low bits */
   config.frameBufferEmulation.N64DepthCompare = 0;
   gDP.changed = CHANGED_RENDERMODE | CHANGED_CYCLETYPE;
   for (cycle = 0; cycle < 4; cycle++)
      for (mode = 0; mode < 0x1000; mode++)
         for (option = 0; option < 4; option++)
         {
            gli_depth_state g;
            uint8_t v[4];
            memset(&gDP.otherMode, 0, sizeof(gDP.otherMode));
            gDP.otherMode.l    = mode;
            gDP.otherMode.h    = cycle << 20;
            gSP.geometryMode   = option & 1 ? G_ZBUFFER : 0;
            gDP.primDepth.z    = option & 2 ? 1.0f : 0.25f;
            memset(&g, 0, sizeof(g));
            gli_drawer_depth_state(&g);
            v[0] = g.test;
            v[1] = g.set & GLI_DS_WRITE ? g.write : 0;
            v[2] = g.set & GLI_DS_COMPARE ? compares[g.compare] : VKR_CMP_LEQUAL;
            v[3] = g.set & GLI_DS_COMPARE ? g.offset : 0;
            note(&depth_of[cycle][0][0], &n_depth[cycle], v, 4);
         }

   /* every set of keys and every target */
   for (k = 0; k < 8; k++)
      for (target = 0; vkr_draw_target_at(target, 0, &t); target++)
      {
         int draws;
         for (draws = VKR_DRAWS_GENERIC; draws <= VKR_DRAWS_COPIES; draws++)
         {
            unsigned n = 0, b, z;
            for (cycle = 0; draws != VKR_DRAWS_COPIES && cycle < 4; cycle++)
               for (b = 0; b < n_blend[cycle][draws]; b++)
               {
                  const uint8_t *v = blend_of[cycle][draws][b];
                  for (z = 0; z < n_depth[cycle]; z++)
                     n = add(want, n, v, depth_of[cycle][z], k, &t);
                  /* GraphicsDrawer.c's, where the shader gives the depth:
                   * always, written, the bias as it was left */
                  n = add(want, n, v, given[0], k, &t);
                  n = add(want, n, v, given[1], k, &t);
               }
            /* by hand: the copies; RDRAMtoColorBuffer.c's generic draw is
             * among the blender's */
            if (draws == VKR_DRAWS_COPIES)
               n = add(want, 0, blend_of[0][0][0], untested, k, &t);
            hold(drawn[draws], k, draws, &t, want, n);
         }
      }
   /* (blend_of's first is none: the first mode's) */
   if (blend_of[0][0][0][0])
      failures++;

   /* how many pipelines that is, for one that has all in them and one that
    * has the blending */
   for (k = 0; k < 2; k++)
      for (pipes[k] = target = 0; vkr_draw_target_at(target, 0, &t); target++)
         pipes[k] += hold("", VKR_KEYS_BLEND | VKR_KEYS_RECTS | (k ? VKR_KEYS_DEPTH : 0), VKR_DRAWS_GENERIC, &t, want, 0)
            + hold("", VKR_KEYS_BLEND | VKR_KEYS_RECTS | (k ? VKR_KEYS_DEPTH : 0), VKR_DRAWS_SHADOW, &t, want, 0)
            + (VKR_FS_COUNT - 1) * hold("", VKR_KEYS_RECTS, VKR_DRAWS_COPIES, &t, want, 0);
   printf("gliden64 states: %d wrong; %u pipelines with the blending in them, %u with the depth test too\n", failures,
         pipes[0], pipes[1]);
   return failures != 0;
}
