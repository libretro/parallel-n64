#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include "../../mupen64plus-video-gliden64/src/CombinerKeyJournal.h"
#include "../../mupen64plus-video-gliden64/src/CombinerKeyPath.h"
#include "OpenGL.h"
#include "Combiner.h"
#include "ShaderCombiner.h"
#include "N64.h"
#include "Common.h"
#include "Textures.h"
#include "Config.h"
#include "../../Graphics/RDP/rdp_yuv.h"

//(sa - sb) * m + a
static const uint32_t saRGBExpanded[] =
{
    COMBINED,           TEXEL0,             TEXEL1,             PRIMITIVE,
    SHADE,              ENVIRONMENT,        ONE,                NOISE,
    ZERO,               ZERO,               ZERO,               ZERO,
    ZERO,               ZERO,               ZERO,               ZERO
};

static const uint32_t sbRGBExpanded[] =
{
    COMBINED,           TEXEL0,             TEXEL1,             PRIMITIVE,
    SHADE,              ENVIRONMENT,        CENTER,             K4,
    ZERO,               ZERO,               ZERO,               ZERO,
    ZERO,               ZERO,               ZERO,               ZERO
};

static const uint32_t mRGBExpanded[] =
{
    COMBINED,           TEXEL0,             TEXEL1,             PRIMITIVE,
    SHADE,              ENVIRONMENT,        SCALE,              COMBINED_ALPHA,
    TEXEL0_ALPHA,       TEXEL1_ALPHA,       PRIMITIVE_ALPHA,    SHADE_ALPHA,
    ENV_ALPHA,          LOD_FRACTION,       PRIM_LOD_FRAC,      K5,
    ZERO,               ZERO,               ZERO,               ZERO,
    ZERO,               ZERO,               ZERO,               ZERO,
    ZERO,               ZERO,               ZERO,               ZERO,
    ZERO,               ZERO,               ZERO,               ZERO
};

static const uint32_t aRGBExpanded[] =
{
    COMBINED,           TEXEL0,             TEXEL1,             PRIMITIVE,
    SHADE,              ENVIRONMENT,        ONE,                ZERO
};

static const uint32_t saAExpanded[] =
{
    COMBINED,           TEXEL0_ALPHA,       TEXEL1_ALPHA,       PRIMITIVE_ALPHA,
    SHADE_ALPHA,        ENV_ALPHA,          ONE,                ZERO
};

static const uint32_t sbAExpanded[] =
{
    COMBINED,           TEXEL0_ALPHA,       TEXEL1_ALPHA,       PRIMITIVE_ALPHA,
    SHADE_ALPHA,        ENV_ALPHA,          ONE,                ZERO
};

static const uint32_t mAExpanded[] =
{
    LOD_FRACTION,       TEXEL0_ALPHA,       TEXEL1_ALPHA,       PRIMITIVE_ALPHA,
    SHADE_ALPHA,        ENV_ALPHA,          PRIM_LOD_FRAC,      ZERO,
};

static const uint32_t aAExpanded[] =
{
    COMBINED,           TEXEL0_ALPHA,       TEXEL1_ALPHA,       PRIMITIVE_ALPHA,
    SHADE_ALPHA,        ENV_ALPHA,          ONE,                ZERO
};

static bool mux_find(DecodedMux *dmux, int index, int src)
{
      if (dmux->decode[index].sa == src) return true;
      if (dmux->decode[index].sb == src) return true;
      if (dmux->decode[index].m == src) return true;
      if (dmux->decode[index].a == src) return true;
   return false;
}

static bool mux_swap(DecodedMux *dmux, int cycle, int src0, int src1)
{
   int i, r;
   r = false;
   for(i = 0; i < 2; i++)
   {
      int ii = (cycle == 0) ? i : (2+i);
      {
         if (dmux->decode[ii].sa == src0) {dmux->decode[ii].sa = src1; r=true;}
         else if (dmux->decode[ii].sa == src1) {dmux->decode[ii].sa = src0; r=true;}

         if (dmux->decode[ii].sb == src0) {dmux->decode[ii].sb = src1; r=true;}
         else if (dmux->decode[ii].sb == src1) {dmux->decode[ii].sb = src0; r=true;}

         if (dmux->decode[ii].m == src0) {dmux->decode[ii].m = src1; r=true;}
         else if (dmux->decode[ii].m == src1) {dmux->decode[ii].m = src0; r=true;}

         if (dmux->decode[ii].a == src0) {dmux->decode[ii].a = src1; r=true;}
         else if (dmux->decode[ii].a == src1) {dmux->decode[ii].a = src0; r=true;}
      }
   }
   return r;
}

static bool mux_replace(DecodedMux *dmux, int cycle, int src, int dest)
{
   int i, r;
   r = false;

   for(i = 0; i < 2; i++)
   {
      int ii = (cycle == 0) ? i : (2+i);
      if (dmux->decode[ii].sa == src) {dmux->decode[ii].sa = dest; r=true;}
      if (dmux->decode[ii].sb == src) {dmux->decode[ii].sb = dest; r=true;}
      if (dmux->decode[ii].m  == src) {dmux->decode[ii].m  = dest; r=true;}
      if (dmux->decode[ii].a  == src) {dmux->decode[ii].a  = dest; r=true;}
   }
   return r;
}

/* Decodes the combiner mux into caller-provided storage. The result
 * used to be heap-allocated and freed by the only caller within the
 * same call (and dereferenced before any NULL check - issue #543);
 * the struct is small and short-lived, so build it on the stack. */
/* lines of each game's (1: a file a game) */
#define COMBINER_JOURNAL_VERSION 2u
#define COMBINER_JOURNAL_OLD_VERSION 1u

static void mux_init(DecodedMux *mux, uint64_t dmux, int flags)
{
   const bool cycle2 = (flags & SC_2CYCLE) != 0;
   int i;

   mux->combine.mux = dmux;
   mux->flags = 0;

   //set to ZERO.
   for(i = 0; i < 4;i++)
   {
      mux->decode[i].sa = ZERO;
      mux->decode[i].sb = ZERO;
      mux->decode[i].m  = ZERO;
      mux->decode[i].a  = ZERO;
   }

   /* one-cycle mode runs the second cycle's settings */
   if (!cycle2)
   {
      mux->decode[0].sa = saRGBExpanded[mux->combine.saRGB1];
      mux->decode[0].sb = sbRGBExpanded[mux->combine.sbRGB1];
      mux->decode[0].m  = mRGBExpanded[mux->combine.mRGB1];
      mux->decode[0].a  = aRGBExpanded[mux->combine.aRGB1];
      mux->decode[1].sa = saAExpanded[mux->combine.saA1];
      mux->decode[1].sb = sbAExpanded[mux->combine.sbA1];
      mux->decode[1].m  = mAExpanded[mux->combine.mA1];
      mux->decode[1].a  = aAExpanded[mux->combine.aA1];
   }
   else
   {
      //rgb cycle 0
      mux->decode[0].sa = saRGBExpanded[mux->combine.saRGB0];
      mux->decode[0].sb = sbRGBExpanded[mux->combine.sbRGB0];
      mux->decode[0].m  = mRGBExpanded[mux->combine.mRGB0];
      mux->decode[0].a  = aRGBExpanded[mux->combine.aRGB0];
      mux->decode[1].sa = saAExpanded[mux->combine.saA0];
      mux->decode[1].sb = sbAExpanded[mux->combine.sbA0];
      mux->decode[1].m  = mAExpanded[mux->combine.mA0];
      mux->decode[1].a  = aAExpanded[mux->combine.aA0];

      //rgb cycle 1
      mux->decode[2].sa = saRGBExpanded[mux->combine.saRGB1];
      mux->decode[2].sb = sbRGBExpanded[mux->combine.sbRGB1];
      mux->decode[2].m  = mRGBExpanded[mux->combine.mRGB1];
      mux->decode[2].a  = aRGBExpanded[mux->combine.aRGB1];
      mux->decode[3].sa = saAExpanded[mux->combine.saA1];
      mux->decode[3].sb = sbAExpanded[mux->combine.sbA1];
      mux->decode[3].m  = mAExpanded[mux->combine.mA1];
      mux->decode[3].a  = aAExpanded[mux->combine.aA1];

      //texel 0/1 are swapped in 2nd cycle.
      mux_swap(mux, 1, TEXEL0, TEXEL1);
      mux_swap(mux, 1, TEXEL0_ALPHA, TEXEL1_ALPHA);

      if (flags & SC_TEXEL1_IS_0)
      {
         mux_replace(mux, G_CYC_1CYCLE, TEXEL1, TEXEL0);
         mux_replace(mux, G_CYC_1CYCLE, TEXEL1_ALPHA, TEXEL0_ALPHA);
         mux_replace(mux, G_CYC_2CYCLE, TEXEL1, TEXEL0);
         mux_replace(mux, G_CYC_2CYCLE, TEXEL1_ALPHA, TEXEL0_ALPHA);
      }
   }

   //simplifying mux:
   i = (flags & SC_LODONE) ? ONE : ZERO;
   mux_replace(mux, G_CYC_1CYCLE, LOD_FRACTION, i);
   mux_replace(mux, G_CYC_2CYCLE, LOD_FRACTION, i);

   //Combiner has initial value of zero in cycle 0
   if (mux_replace(mux, G_CYC_1CYCLE, COMBINED, ZERO))
      LOG(LOG_VERBOSE, "SC Setting CYCLE1 COMBINED to ZERO\n");

   if (mux_replace(mux, G_CYC_1CYCLE, COMBINED_ALPHA, ZERO))
      LOG(LOG_VERBOSE, "SC Setting CYCLE1 COMBINED_ALPHA to ZERO\n");

   if (!config.enableNoise)
   {
      if (mux_replace(mux, G_CYC_1CYCLE, NOISE, ZERO))
         LOG(LOG_VERBOSE, "SC Setting CYCLE1 NOISE to ZERO\n");

      if (mux_replace(mux, G_CYC_2CYCLE, NOISE, ZERO))
         LOG(LOG_VERBOSE, "SC Setting CYCLE2 NOISE to ZERO\n");

   }

   //mutiplying by zero: (A-B)*0 + C = C
   for(i = 0 ; i < 4; i++)
   {
      if (mux->decode[i].m == ZERO)
      {
         mux->decode[i].sa = ZERO;
         mux->decode[i].sb = ZERO;
      }
   }

   //(A1-B1)*C1 + D1
   //(A2-B2)*C2 + D2
   //1. ((A1-B1)*C1 + D1 - B2)*C2 + D2 = A1*C1*C2 - B1*C1*C2 + D1*C2 - B2*C2 + D2
   //2. (A2 - (A1-B1)*C1 - D1)*C2 + D2 = A2*C2 - A1*C1*C2 + B1*C1*C2 - D1*C2 + D2
   //3. (A2 - B2)*((A1-B1)*C1 + D1) + D2 = A2*A1*C1 - A2*B1*C1 + A2*D1 - B2*A1*C1 + B2*B1*C1 - B2*D1 + D2
   //4. (A2-B2)*C2 + (A1-B1)*C1 + D1 = A2*C2 - B2*C2 + A1*C1 - B1*C1 + D1

   if (cycle2)
   {

      if (!mux_find(mux, 2, COMBINED))
         mux->flags |= SC_IGNORE_RGB0;

      if (!(mux_find(mux, 2, COMBINED_ALPHA) || mux_find(mux, 3, COMBINED_ALPHA) || mux_find(mux, 3, COMBINED)))
         mux->flags |= SC_IGNORE_ALPHA0;

      if (mux->decode[2].sa == ZERO && mux->decode[2].sb == ZERO && mux->decode[2].m == ZERO && mux->decode[2].a == COMBINED)
         mux->flags |= SC_IGNORE_RGB1;

      if (mux->decode[3].sa == ZERO && mux->decode[3].sb == ZERO && mux->decode[3].m == ZERO &&
            (mux->decode[3].a == COMBINED_ALPHA || mux->decode[3].a == COMBINED))
         mux->flags |= SC_IGNORE_ALPHA1;
   }

}

static void Combiner_PrebuildKey(void *ctx, uint64_t key, unsigned flags)
{
   DecodedMux dmux;
   (void)ctx;
   flags |= (unsigned)(key >> SC_KEY_FLAGS) << 4;
   mux_init(&dmux, key & (((uint64_t)1 << SC_KEY_FLAGS) - 1), (int)flags);
   ShaderCombiner_Prebuild(&dmux, (int)flags);
}

void Combiner_Init(void)
{
   char path[PATH_MAX_LENGTH];
   char folder[PATH_MAX_LENGTH];
   char game[COMBINER_JOURNAL_GAME + 1];

   ShaderCombiner_Init();
   /* one journal every game shares, this game's keys built; the files a
    * game of before read into it once */
   combiner_key_shared(path, folder, sizeof(path), "gln64", game, gfx_info.HEADER);
   if (!combiner_journal_read_game(path, COMBINER_JOURNAL_VERSION, game, Combiner_PrebuildKey, NULL)
         && combiner_journal_gather(path, COMBINER_JOURNAL_VERSION, folder, "gln64_", COMBINER_JOURNAL_OLD_VERSION))
      combiner_journal_read_game(path, COMBINER_JOURNAL_VERSION, game, Combiner_PrebuildKey, NULL);
   ShaderCombiner_OpenJournal(path, game);
}

void Combiner_Destroy(void)
{
   ShaderCombiner_Destroy();
}

/* What the blender does with a color of its own that the shader has to: one of
 * SC_BLENDERS, or 0.
 *
 * The RDP writes P*A + M*B only where a pixel is blended; without FORCE_BL
 * that is an edge, and any other pixel is P alone. The first cycle of two
 * always blends. Where M is the memory, the blend function is left that part. */
static int blender_color(float *goes)
{
   enum { FROM_COMBINER, FROM_MEMORY, FROM_BLEND, FROM_FOG };
   const struct gDPOtherMode *o = &gDP.otherMode;
   const bool two = o->cycleType == G_CYC_2CYCLE;
   const unsigned p = two ? o->c2_m1a : o->c1_m1a;
   const unsigned m = two ? o->c2_m2a : o->c1_m2a;
   const unsigned a = two ? o->c2_m1b : o->c1_m1b;
   const unsigned b = two ? o->c2_m2b : o->c1_m2b;
   /* the coverage in the alpha's place: a whole pixel's is 1 */
   const bool one = o->alphaCvgSel && !o->cvgXAlpha;
   rdp_blender solved;

   if (o->cycleType >= G_CYC_COPY)
      return 0;
   if (Combiner_Blender(&solved) && solved.goes)
   {
      memcpy(goes, solved.toward, sizeof(solved.toward));
      return SC_BLENDGOES;
   }
   if (!o->forceBlender && (p == FROM_BLEND || p == FROM_FOG))
      return SC_BLENDCOLOR;
   if (o->forceBlender && p == FROM_BLEND && a == 0 && b == 0 && (m == FROM_MEMORY || one))
      return SC_BLENDCOLOR;
   if ((two || o->forceBlender) && o->c1_m1b == 0 && o->c1_m2b == 0 && !one)
   {
      if (o->c1_m1a == FROM_BLEND && o->c1_m2a == FROM_COMBINER)
         return SC_BLENDFROM;
      if (o->c1_m1a == FROM_COMBINER && o->c1_m2a == FROM_BLEND)
         return SC_BLENDTO;
   }
   return 0;
}

int Combiner_Blender(rdp_blender *solved)
{
   return gDP.otherMode.cycleType < G_CYC_COPY
      && rdp_blender_solve(gDP.otherMode.l, gDP.otherMode.cycleType == G_CYC_2CYCLE, &gDP.blendColor.r, &gDP.fogColor.r, solved);
}

float Combiner_AlphaCut(void)
{
   const struct gDPOtherMode *o = &gDP.otherMode;
   float cut = -1.0f;

   /* the compare, where the alpha is not the coverage, which is whole: with
    * the blend color's, or with a chance, that none is not given */
   if ((o->alphaCompare & G_AC_THRESHOLD) && (!o->alphaCvgSel || o->cvgXAlpha))
      cut = o->alphaCompare == G_AC_THRESHOLD ? gDP.blendColor.a : 1.0f / 255.0f;
   /* the coverage times the alpha, where it is looked at */
   if (GDP_CVG_ALPHA_CUTS(*o) && cut < GDP_CVG_ALPHA_LEAST(*o) / 255.0f)
      cut = GDP_CVG_ALPHA_LEAST(*o) / 255.0f;
   return cut;
}

bool Combiner_Fogs(void)
{
   enum { FROM_COMBINER = 0, FROM_FOG = 3, SHADE_A = 2, ONE_LESS_A = 0 };
   const struct gDPOtherMode *o = &gDP.otherMode;
   const bool two = o->cycleType == G_CYC_2CYCLE;

   if (o->cycleType >= G_CYC_COPY)
      return false;
   /* (Rare's microcodes leave the blender none without the mode) */
   if (!(gSP.geometryMode & G_FOG) && (GBI_GetCurrentMicrocodeType() == F3DDKR || GBI_GetCurrentMicrocodeType() == F3DJFG))
      return false;
   if ((two || o->forceBlender) && o->c1_m1a == FROM_FOG && o->c1_m1b == SHADE_A
         && o->c1_m2a == FROM_COMBINER && o->c1_m2b == ONE_LESS_A)
      return true;
   return two && o->forceBlender && o->c2_m1a == FROM_FOG && o->c2_m1b == SHADE_A
      && o->c2_m2a == FROM_COMBINER && o->c2_m2b == ONE_LESS_A;
}

const float *Combiner_BlendColor(void)
{
   const unsigned p = gDP.otherMode.cycleType == G_CYC_2CYCLE ? gDP.otherMode.c2_m1a : gDP.otherMode.c1_m1a;
   static float goes[4];
   const int kind = blender_color(goes);
   if (!kind)
      return NULL;
   if (kind == SC_BLENDGOES)
      return goes;
   return kind == SC_BLENDCOLOR && p == 3 ? &gDP.fogColor.r : &gDP.blendColor.r;
}

/* does a cycle that runs multiply by LOD_FRACTION? */
static bool reads_lod_fraction(uint64_t mux, bool cycle2)
{
   struct gDPCombine c;
   c.mux = mux;
   return c.mRGB1 == G_CCMUX_LOD_FRACTION || c.mA1 == G_ACMUX_LOD_FRACTION
      || (cycle2 && (c.mRGB0 == G_CCMUX_LOD_FRACTION || c.mA0 == G_ACMUX_LOD_FRACTION));
}

void Combiner_Set(uint64_t mux, int flags)
{
   DecodedMux dmux;

   //determine flags
   if (flags == -1 && gDP.otherMode.cycleType == G_CYC_FILL)
      /* the fill color, by neither the blender nor a compare */
      flags = 0;
   else if (flags == -1)
   {
      float goes[4];
      flags = blender_color(goes);
      if (flags)
         ;
      else if (Combiner_Fogs())
         flags |= SC_FOGENABLED;

      if (gDP.otherMode.cycleType == G_CYC_COPY)
      {
         /* what is transparent, whatever the threshold and the blender's modes */
         if (gDP.otherMode.alphaCompare & G_AC_THRESHOLD)
            flags |= SC_ALPHAENABLED | SC_ALPHAGREATER;
      }
      else if (Combiner_AlphaCut() >= 0.0f)
      {
         flags |= SC_ALPHAENABLED;
         if (Combiner_AlphaCut() > 0.0f)
            flags |= SC_ALPHAGREATER;
      }

      if (gDP.otherMode.cycleType == G_CYC_2CYCLE)
         flags |= SC_2CYCLE;

      if (rdp_yuv_texel1_is_0(gDP.otherMode.h))
         flags |= SC_TEXEL1_IS_0;

      if (!gDP.otherMode.textureLOD && !gDP.otherMode.textureSharpen && !gDP.otherMode.textureDetail
            && gSP.texture.level == 0 && reads_lod_fraction(mux, (flags & SC_2CYCLE) != 0))
         flags |= SC_LODONE;
   }

   mux_init(&dmux, mux, flags);

   ShaderCombiner_Set(&dmux, flags);
}
