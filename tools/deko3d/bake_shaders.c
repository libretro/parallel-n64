/* The deko3d renderer's shaders, made ahead for one of the consoles:
 *
 *   bake_shaders <.inc to write>
 *
 * GLideN64's by each of the settings they are written by, and Glide64's,
 * Rice's and glN64's: every shader but a combiner's own, which is a game's.
 * Built with -DBAKE_SWITCH2 it is the Switch 2's set, made by uam2
 * (spv_drako3d.c), otherwise the Switch's (spv_maxwell.c). dk_baked.c has
 * what is written here. "make bake_deko3d_shaders" makes both.
 *
 * C89. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <encodings/xxh3.h>

#include "vk_shaders.h"
#include "dx_quads.h"
#include "dk_baked.h"
#ifdef BAKE_SWITCH2
#include "spv_drako3d.h"
#else
#include "spv_maxwell.h"
#endif
#include "../../Config.h"
#include "../../NoiseTexture.h"
#include "../../mupen64plus-video-glide64/src/Glitch64/glitch64_vk_shaders.h"
#include "RiceVkShaders.h"
#include "gln64VkShaders.h"

#define MAX_SHADERS 1024

typedef struct baked
{
   uint64_t  key;
   uint8_t  *bytes;   /* control and code */
   dkb_entry entry;
} baked;

static baked s_baked[MAX_SHADERS];
static unsigned s_count;
static unsigned s_group;
static spv_module s_module;
#ifndef BAKE_SWITCH2
static void *s_scratch;
static mxw_bindings s_bind;
#endif

#ifdef BAKE_SWITCH2
static uint32_t slot_of(const void *user, enum dk2_kind kind, uint32_t set, uint32_t binding)
{
   (void)user;
   (void)set;
   return DKB_SLOT(kind, binding);
}
#endif

static int by_key(const void *a, const void *b)
{
   const uint64_t x = ((const baked*)a)->key, y = ((const baked*)b)->key;
   return x < y ? -1 : x > y;
}

static void bake(const uint32_t *words, unsigned count, const char *what)
{
   const uint8_t *control, *code;
   uint32_t control_size;
   uint64_t key;
   baked *b = &s_baked[s_count];
   unsigned k;
#ifdef BAKE_SWITCH2
   char err[256];
   dk2_shader m;
#else
   mxw_shader m;
#endif
   if (!words || s_count == MAX_SHADERS)
   {
      fprintf(stderr, "%s: not written\n", what);
      exit(1);
   }
   key = xxh3_64(words, count * sizeof(*words), 0);
   for (k = 0; k < s_count; k++)
      if (s_baked[k].key == key)
         return;
#ifdef BAKE_SWITCH2
   if (!dk2_from_spirv(words, count, slot_of, NULL, &m, err, sizeof(err)))
   {
      fprintf(stderr, "%s: %s\n", what, err);
      exit(1);
   }
   control                = m.dk2_control;
   control_size           = m.dk2_control_size;
   code                   = m.dk2_code;
   b->entry.dkb_code_size = m.dk2_code_size;
   b->entry.dkb_scratch   = m.dk2_warp_scratch;
   b->entry.dkb_textures  = m.dk2_textures;
   b->entry.dkb_images    = m.dk2_images;
#else
   if (mxw_from_spirv(s_scratch, words, count, &s_bind, &m))
   {
      fprintf(stderr, "%s: refused at line %d\n", what, mxw_refused_at(s_scratch));
      exit(1);
   }
   control                = m.mxw_control;
   control_size           = MXW_CONTROL_SIZE;
   code                   = m.mxw_code;
   b->entry.dkb_code_size = m.mxw_code_size;
   b->entry.dkb_scratch   = m.mxw_warp_scratch;
   b->entry.dkb_textures  = m.mxw_textures;
   b->entry.dkb_images    = m.mxw_images;
#endif
   b->key                    = key;
   b->entry.dkb_group        = s_group;
   b->entry.dkb_key_hi       = (uint32_t)(key >> 32);
   b->entry.dkb_key_lo       = (uint32_t)key;
   b->entry.dkb_control_size = control_size;
   if (!(b->bytes = (uint8_t*)malloc(control_size + b->entry.dkb_code_size)))
      exit(1);
   memcpy(b->bytes, control, control_size);
   memcpy(b->bytes + control_size, code, b->entry.dkb_code_size);
#ifdef BAKE_SWITCH2
   dk2_free(&m);
#endif
   s_count++;
}

/* GLideN64's, by a bit a setting: the generic combiner, or all the others */
static void bake_gliden64(unsigned bits, int generic)
{
   vkr_shader_config cfg;
   vkr_combiner_desc none;
   const uint32_t *w;
   unsigned count = 0;
   int k;
   memset(&none, 0, sizeof(none));
   memset(&cfg, 0, sizeof(cfg));
   cfg.legacy_blending      = bits & 1;
   cfg.noise                = (bits >> 1) & 1;
   cfg.fragment_depth_write = (bits >> 2) & 1;
   cfg.n64_depth_compare    = (bits >> 3) & 1;
   cfg.enable_lod           = (bits >> 4) & 1;
   cfg.filter_mode          = (bits >> 5) & 3;
   cfg.three_point          = (cfg.filter_mode & 1) == BILINEAR_3POINT;
   cfg.ms_resolved          = 1;
   cfg.noise_width          = NOISE_TEX_WIDTH;
   cfg.noise_height         = NOISE_TEX_HEIGHT;
   if (generic)
   {
      w = vkr_write_combiner(&s_module, &cfg, &none, 1, &count);
      bake(w, count, "generic combiner");
      return;
   }
   for (k = 0; k < VKR_VS_COUNT; k++)
   {
      w = vkr_write_vertex(&s_module, &cfg, k, &count);
      bake(w, count, "vertex");
   }
   for (k = 0; k < VKR_FS_COUNT; k++)
   {
      w = vkr_write_special(&s_module, &cfg, k, &count);
      bake(w, count, "special");
   }
}

int main(int argc, char **argv)
{
   const uint32_t *w;
   FILE *out;
   static dkb_group groups[16];
   unsigned count = 0, bits, i, g, at = 0, column = 0;
   int k;
   if (argc != 2)
   {
      fprintf(stderr, "usage: bake_shaders <.inc to write>\n");
      return 2;
   }
   if (!spv_init(&s_module))
      return 1;
#ifndef BAKE_SWITCH2
   if (!(s_scratch = malloc(mxw_scratch_size())))
      return 1;
   DKB_BINDINGS(&s_bind);
#endif
   for (bits = 0; bits < 128; bits++)
      bake_gliden64(bits, 0);
   for (k = 0; k < DXQ_COUNT; k++)
   {
      if (k == DXQ_FS_DEPTH_RESOLVE || k == DXQ_FS_COLOR_RESOLVE)
         continue;
      w = dxq_write(&s_module, k, 1, &count);
      bake(w, count, "quad");
   }
   w = glitch64_vk_vertex(&s_module, &count);
   bake(w, count, "glitch64 vertex");
   for (k = 0; k < 2; k++)
   {
      w = glitch64_vk_fragment(&s_module, k, NULL, &count);
      bake(w, count, "glitch64 fragment");
      w = gln64_vk_vertex(&s_module, k, &count);
      bake(w, count, "gln64 vertex");
      w = gln64_vk_fragment(&s_module, k, &count);
      bake(w, count, "gln64 fragment");
   }
   w = rice_vk_vertex(&s_module, &count);
   bake(w, count, "rice vertex");
   w = rice_vk_fragment(&s_module, &count);
   bake(w, count, "rice fragment");
   for (bits = 0; bits < 128; bits++)
   {
      s_group = 1 + bits / 16;
      bake_gliden64(bits, 1);
   }

   if (!(out = fopen(argv[1], "wb")))
      return 1;
   qsort(s_baked, s_count, sizeof(s_baked[0]), by_key);
   fprintf(out, "/* Made by tools/deko3d/bake_shaders.c: not to be edited */\n"
         "static const uint8_t baked_packed[] = {\n");
   for (g = 0; g <= s_group; g++)
   {
      char raw[1024], command[3072];
      FILE *f;
      int c;
      snprintf(raw, sizeof(raw), "%s.raw", argv[1]);
      if (!(f = fopen(raw, "wb")))
         return 1;
      groups[g].dkb_packed = at;
      for (i = 0; i < s_count; i++)
      {
         dkb_entry *e = &s_baked[i].entry;
         if (e->dkb_group != g)
            continue;
         e->dkb_offset       = groups[g].dkb_size;
         groups[g].dkb_size += e->dkb_control_size + e->dkb_code_size;
         fwrite(s_baked[i].bytes, 1, e->dkb_control_size + e->dkb_code_size, f);
         free(s_baked[i].bytes);
      }
      if (fclose(f))
         return 1;
      snprintf(command, sizeof(command), "zstd -q -f --ultra -22 --no-check \"%s\" -o \"%s.zst\"", raw, raw);
      if (system(command))
         return 1;
      remove(raw);
      strcat(raw, ".zst");
      if (!(f = fopen(raw, "rb")))
         return 1;
      for (; (c = fgetc(f)) != EOF; at++)
         fprintf(out, "%d,%s", c, ++column % 32 ? "" : "\n");
      fclose(f);
      remove(raw);
      groups[g].dkb_packed_size = at - groups[g].dkb_packed;
   }
   fprintf(out, "\n};\nstatic const dkb_group baked_groups[] = {\n");
   for (g = 0; g <= s_group; g++)
      fprintf(out, "   { %uu, %uu, %uu },\n", (unsigned)groups[g].dkb_packed, (unsigned)groups[g].dkb_packed_size,
            (unsigned)groups[g].dkb_size);
   fprintf(out, "};\n/* by key */\nstatic const dkb_entry baked_entries[] = {\n");
   for (i = 0; i < s_count; i++)
   {
      const dkb_entry *e = &s_baked[i].entry;
      fprintf(out, "   { 0x%08xu, 0x%08xu, %uu, %uu, %uu, %uu, %uu, 0x%xu, 0x%xu },\n", (unsigned)e->dkb_key_hi,
            (unsigned)e->dkb_key_lo, (unsigned)e->dkb_group, (unsigned)e->dkb_offset, (unsigned)e->dkb_control_size,
            (unsigned)e->dkb_code_size, (unsigned)e->dkb_scratch, (unsigned)e->dkb_textures, (unsigned)e->dkb_images);
   }
   fprintf(out, "};\n");
   spv_free(&s_module);
#ifndef BAKE_SWITCH2
   free(s_scratch);
#endif
   if (fclose(out))
      return 1;
   printf("%s: %u shaders in %u groups, %u bytes\n", argv[1], s_count, s_group + 1, at);
   return 0;
}
