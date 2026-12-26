/* The Direct3D 9 renderer's shaders for shader model 2 (dx9_shaders.h). C89. */

#include <stddef.h>
#include <string.h>

#include "dx9_shaders.h"
#include "../CombinerValues.h"

void dx9_two_for(dx9_two *t, unsigned caps, unsigned temps, unsigned slots)
{
   memset(t, 0, sizeof(*t));
   t->plain.temps    = 12;
   t->plain.order    = 3;
   t->plain.slots    = 64;
   t->plain.textures = 32;
   t->more           = t->plain;
   t->more.slots     = 0;
   /* (what has no more room than 2.0 has nothing here) */
   if (slots <= 96 || temps < 12)
      return;
   t->more.x         = 1;
   t->more.slots     = (uint16_t)(slots > 512 ? 512 : slots);
   t->more.textures  = (caps & DX9_ANY_TEXTURES) ? t->more.slots : 32;
   t->more.temps     = (uint8_t)(temps > 32 ? 32 : temps);
   t->more.order     = (caps & DX9_ANY_DEPENDENT) ? 0xff : 3;
   t->more.swizzles  = (caps & DX9_ANY_SWIZZLE) != 0;
   t->more.gradients = (caps & DX9_GRADIENTS) != 0;
}

#define DX9_AT(N) ((unsigned)(offsetof(CombinerValues, N) / 16)), ((unsigned)(offsetof(CombinerValues, N) / 4 % 4))
#define DX9_HAS(N) (sizeof(((CombinerValues*)0)->N) / 4)

static void mark(uint8_t *bits, unsigned first, unsigned reg, unsigned comp, unsigned count)
{
   for (; count; count--)
   {
      bits[first + reg] |= (uint8_t)(1u << comp);
      if (++comp == 4)
      {
         comp = 0;
         reg++;
      }
   }
}

void dx9_combiner_registers(uint8_t *unit, uint8_t *known, unsigned first)
{
#define UNIT(N) mark(unit, first, DX9_AT(N), DX9_HAS(N))
#define KNOWN(N) mark(known, first, DX9_AT(N), DX9_HAS(N))
   UNIT(fogColor);
   UNIT(centerColor);
   UNIT(scaleColor);
   UNIT(blendColor);
   UNIT(envColor);
   UNIT(primColor);
   UNIT(rectColor);
   UNIT(alphaTestValue);
   UNIT(minLod);
   UNIT(primLod);
   KNOWN(blendMux1);
   KNOWN(blendMux2);
   KNOWN(fbMonochrome);
   KNOWN(fbFixedAlpha);
   KNOWN(msTexEnabled);
   KNOWN(textureFormat);
   KNOWN(fogUsage);
   KNOWN(forceBlendCycle1);
   KNOWN(forceBlendCycle2);
   KNOWN(alphaCompareMode);
   KNOWN(alphaDitherMode);
   KNOWN(colorDitherMode);
   KNOWN(maxTile);
   KNOWN(enableLod);
   KNOWN(textureDetail);
   KNOWN(textureFilterMode);
   KNOWN(textureConvert);
   KNOWN(enableAlphaTest);
   KNOWN(alphaCvgSel);
   KNOWN(cvgXAlpha);
   KNOWN(enableDepth);
   KNOWN(enableDepthCompare);
   KNOWN(enableDepthUpdate);
   KNOWN(depthMode);
   KNOWN(depthSource);
   KNOWN(renderTarget);
#undef UNIT
#undef KNOWN
}

int dx9_fit(void *scratch, spv_module *m, const sm3_options *o, const dx9_two *two,
      dx9_writer write, void *ctx, dx_blob *out, sm3_info *info, unsigned *less, int *x)
{
   static const uint8_t more[] = { 0, SPV_LESS_SLOPES, SPV_LESS_DITHER, SPV_LESS_HALOS, SPV_LESS_WRAP, SPV_LESS_TAPS,
      SPV_LESS_LEVELS, SPV_LESS_NOISE };
   sm3_options opts = *o;
   unsigned i, without = 0, count = 0;
   int      done = 0;
   m->terse = 1;
   for (i = 0; i < sizeof(more) && !done; i++)
   {
      const uint32_t *w;
      without  |= more[i];
      m->less   = without;
      m->linear = 0;
      if (!(w = write(ctx, m, &count)))
         break;
      opts.two = &two->plain;
      *x       = 0;
      done     = sm3_from_spirv(scratch, w, count, &opts, out, info) == 0;
      if (!done && two->more.slots)
      {
         opts.two = &two->more;
         *x       = 1;
         done     = sm3_from_spirv(scratch, w, count, &opts, out, info) == 0;
      }
   }
   m->terse = 0;
   m->less  = 0;
   *less    = without;
   return done ? 0 : -1;
}
