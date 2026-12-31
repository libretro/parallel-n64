/* Every shader the Vulkan backend writes is valid SPIR-V: the generic
 * combiner and the special shaders under every setting that shapes them,
 * and random combiners. Each module goes through spirv-val. C89.
 *
 * The combiners also take shade, the input at location 0, in screen
 * space (NoPerspective), as the RDP interpolates it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vk_spirv.h>
#include <vk_shaders.h>
#include "../mupen64plus-video-glide64/src/Glitch64/glitch64_vk_shaders.h"
#include "../mupen64plus-video-rice/src/RiceVkShaders.h"
#include "../mupen64plus-video-gln64/src/gln64VkShaders.h"

static spv_module module_;
static unsigned   checked, failures;

/* Whether the Input variable at location 0 is decorated NoPerspective */
static int shade_noperspective(const uint32_t *words, unsigned count)
{
   unsigned i, j;
   for (i = 5; i < count; i += words[i] >> 16)
   {
      uint32_t id;
      int input = 0, noperspective = 0;
      if ((words[i] & 0xffff) != 71 || words[i + 2] != 30 || words[i + 3] != 0)
         continue; /* OpDecorate id Location 0 */
      id = words[i + 1];
      for (j = 5; j < count; j += words[j] >> 16)
      {
         if ((words[j] & 0xffff) == 59 && words[j + 2] == id && words[j + 3] == 1)
            input = 1; /* OpVariable, Input */
         if ((words[j] & 0xffff) == 71 && words[j + 1] == id && words[j + 2] == 13)
            noperspective = 1;
      }
      if (input)
         return noperspective;
   }
   return 0;
}

/* The id an OpLoad gives of the input at @location, or 0 */
static uint32_t loaded_input(const uint32_t *words, unsigned count, uint32_t location)
{
   unsigned i, j, k;
   for (i = 5; i < count; i += words[i] >> 16)
   {
      if ((words[i] & 0xffff) != 71 || words[i + 2] != 30 || words[i + 3] != location)
         continue;
      for (j = 5; j < count; j += words[j] >> 16)
      {
         if ((words[j] & 0xffff) != 59 || words[j + 2] != words[i + 1] || words[j + 3] != 1)
            continue; /* OpVariable, Input */
         for (k = 5; k < count; k += words[k] >> 16)
            if ((words[k] & 0xffff) == 61 && words[k + 3] == words[i + 1])
               return words[k + 2];
      }
   }
   return 0;
}

/* Or given times w and divided by it in the pixel, whatever the driver makes
 * of NoPerspective: the input at 0 over the one at 3, or the second of the
 * two at 4, spread to its size */
static int shade_over_w(const uint32_t *words, unsigned count)
{
   const uint32_t shade = loaded_input(words, count, 0), alone = loaded_input(words, count, 3), both = loaded_input(words, count, 4);
   uint32_t second = 0, spread[2] = { 0, 0 };
   unsigned i;
   for (i = 5; shade && i < count; i += words[i] >> 16)
   {
      if ((words[i] & 0xffff) == 81 && both && words[i + 3] == both && words[i + 4] == 1)
         second = words[i + 2]; /* OpCompositeExtract */
      if ((words[i] & 0xffff) == 80 && alone && words[i + 3] == alone)
         spread[0] = words[i + 2]; /* OpCompositeConstruct */
      if ((words[i] & 0xffff) == 80 && second && words[i + 3] == second)
         spread[1] = words[i + 2];
      if ((words[i] & 0xffff) == 136 && words[i + 3] == shade && words[i + 4]
            && (words[i + 4] == spread[0] || words[i + 4] == spread[1]))
         return 1; /* OpFDiv */
   }
   return 0;
}

static void check_shade(const uint32_t *words, unsigned count, const char *what)
{
   if (words && !shade_noperspective(words, count) && !shade_over_w(words, count))
   {
      printf("FAIL %s: shade interpolated with perspective\n", what);
      failures++;
   }
}

static void validate(const uint32_t *words, unsigned count, const char *what)
{
   FILE *f;
   int   rc;

   if (!words)
   {
      printf("FAIL %s: did not fit\n", what);
      failures++;
      return;
   }
   f = fopen("spirv_check.spv", "wb");
   if (!f)
   {
      printf("FAIL cannot write\n");
      failures++;
      return;
   }
   fwrite(words, sizeof(uint32_t), count, f);
   fclose(f);
   rc = system("spirv-val --target-env vulkan1.0 spirv_check.spv");
   checked++;
   if (rc != 0)
   {
      char cmd[128];
      printf("FAIL %s\n", what);
      failures++;
      sprintf(cmd, "cp spirv_check.spv failed_%u.spv", failures);
      if (failures < 8 && system(cmd) != 0)
         printf("could not keep it\n");
   }
}

static int rnd(int n) { return rand() % n; }

static void random_stage(int *ops)
{
   int n = rnd(4) + 1, i;
   for (i = 0; i < 4; i++)
      ops[i] = -1;
   if (rnd(4) == 0)
   {
      ops[0] = (4 << 8) | rnd(21);
      ops[1] = rnd(21);
      ops[2] = rnd(21);
      return;
   }
   ops[0] = rnd(21);
   for (i = 1; i < n; i++)
      ops[i] = ((rnd(3) + 1) << 8) | rnd(21);
}

int main(int argc, char **argv)
{
   vkr_shader_config cfg;
   unsigned          count = 0;
   const uint32_t   *words;
   unsigned          bits;
   int               filter, msaa, i, k, randoms;

   randoms = argc > 1 ? atoi(argv[1]) : 40;
   if (!spv_init(&module_))
      return 1;

   memset(&cfg, 0, sizeof(cfg));
   cfg.noise_width  = 640;
   cfg.noise_height = 580;

   /* Glide64's: its vertex shader, its combiner and its depth image's */
   words = glitch64_vk_vertex(&module_, &count);
   validate(words, count, "glitch64 vertex");
   words = glitch64_vk_fragment(&module_, 0, NULL, &count);
   validate(words, count, "glitch64 combiner");
   check_shade(words, count, "glitch64 combiner");
   words = glitch64_vk_fragment(&module_, 1, NULL, &count);
   validate(words, count, "glitch64 depth image");
   /* Rice's: its vertex shader and its one combiner (its shade
    * interpolated with perspective, as Rice's GL program has it) */
   words = rice_vk_vertex(&module_, &count);
   validate(words, count, "rice vertex");
   words = rice_vk_fragment(&module_, &count);
   validate(words, count, "rice combiner");
   /* glN64's: its vertex shader, with config.zHack's depth and without,
    * and its one combiner */
   words = gln64_vk_vertex(&module_, 0, &count);
   validate(words, count, "gln64 vertex");
   words = gln64_vk_vertex(&module_, 1, &count);
   validate(words, count, "gln64 vertex, zhack");
   words = gln64_vk_fragment(&module_, 0, &count);
   validate(words, count, "gln64 combiner");
   words = gln64_vk_fragment(&module_, 1, &count);
   validate(words, count, "gln64 combiner, 3-point");
   /* combiners' own: random inputs, every flag on and off */
   for (i = 0; i < randoms; i++)
   {
      int key[G64VK_KEY_WORDS];
      char what[64];
      for (k = 0; k < 16; k++)
         key[k] = rnd(GLITCH64_IN_COUNT);
      key[16] = rnd(1 << 10) & ~G64VK_COPY;
      sprintf(what, "glitch64 own combiner %d", i);
      words = glitch64_vk_fragment(&module_, 0, key, &count);
      validate(words, count, what);
      check_shade(words, count, what);
   }
   /* glN64's own: random inputs, each stage used or not, fog, the alpha
    * test and its forms on and off */
   for (i = 0; i < randoms; i++)
   {
      int key[GLN64_VK_KEY];
      char what[64];
      for (k = 0; k < 16; k++)
         key[k] = rnd(GLN64_VK_INPUTS);
      key[16] = rnd(1 << 10);
      sprintf(what, "gln64 own combiner %d", i);
      words = gln64_vk_fragment_own(&module_, key, &count);
      validate(words, count, what);
   }
   /* Rice's own: random inputs (a colour's alpha among them), every
    * stage, saturation, fog and the alpha test on and off */
   for (i = 0; i < randoms; i++)
   {
      int key[RICE_VK_KEY];
      char what[64];
      for (k = 0; k < 16; k++)
         key[k] = rnd(2 * RICE_VK_INPUTS);
      key[16] = rnd(1 << 8) | (rnd(2) ? RICE_VK_FOG : 0) | (rnd(2) ? RICE_VK_ALPHA : 0);
      sprintf(what, "rice own combiner %d", i);
      words = rice_vk_fragment_own(&module_, key, &count);
      validate(words, count, what);
   }

   for (bits = 0; bits < 32; bits++)
   {
      cfg.legacy_blending      = (bits & 1) != 0;
      cfg.noise                = (bits & 2) != 0;
      cfg.fragment_depth_write = (bits & 4) != 0;
      cfg.n64_depth_compare    = (bits & 8) != 0;
      cfg.enable_lod           = (bits & 16) != 0;
      cfg.interlock            = cfg.n64_depth_compare && (bits & 3) == 3;
      for (filter = 0; filter < 4; filter++)
      {
         cfg.filter_mode = filter;
         cfg.three_point = (filter & 1) == 0;
         for (msaa = 0; msaa <= 4; msaa += 4)
         {
            vkr_combiner_desc desc;
            char what[64];
            cfg.msaa = msaa;
            memset(&desc, 0, sizeof(desc));
            sprintf(what, "generic bits %u filter %d msaa %d", bits, filter, msaa);
            words = vkr_write_combiner(&module_, &cfg, &desc, 1, &count);
            validate(words, count, what);
            check_shade(words, count, what);
         }
      }
   }

   cfg.msaa = 2;
   for (i = 0; i < randoms; i++)
   {
      vkr_combiner_desc desc;
      char what[64];
      int cycle = rnd(4);

      memset(&desc, 0, sizeof(desc));
      for (k = 0; k < 4; k++)
         random_stage(&desc.ops[k * 4]);
      desc.flags = rnd(1 << 12) | (cycle << VKR_CF_CYCLE_SHIFT);
      cfg.legacy_blending      = rnd(2);
      cfg.noise                = rnd(2);
      cfg.writers              = rnd(2);
      cfg.fragment_depth_write = rnd(2);
      cfg.n64_depth_compare    = rnd(2);
      cfg.enable_lod           = rnd(2);
      cfg.filter_mode          = rnd(4);
      cfg.three_point          = (cfg.filter_mode & 1) == 0;
      cfg.interlock            = cfg.n64_depth_compare && rnd(2);
      sprintf(what, "combiner %d", i);
      words = vkr_write_combiner(&module_, &cfg, &desc, 0, &count);
            validate(words, count, what);
            check_shade(words, count, what);
   }

   for (k = 0; k < VKR_VS_COUNT; k++)
   {
      char what[32];
      sprintf(what, "vertex %d", k);
      words = vkr_write_vertex(&module_, &cfg, k, &count);
            validate(words, count, what);
   }
   /* what is pushed in place of a pipeline's state: the generic program and
    * the vertex shaders, the triangles' with a rect's vertices too */
   for (bits = 0; bits < 16; bits++)
   {
      vkr_combiner_desc desc;
      char what[48];
      cfg.folded               = 1 + (int)(bits & 1);
      cfg.fragment_depth_write = (bits & 2) != 0;
      cfg.n64_depth_compare    = (bits & 4) != 0;
      cfg.writers              = (bits & 8) != 0;
      cfg.interlock            = 0;
      memset(&desc, 0, sizeof(desc));
      sprintf(what, "generic, folded, bits %u", bits);
      words = vkr_write_combiner(&module_, &cfg, &desc, 1, &count);
            validate(words, count, what);
            check_shade(words, count, what);
      for (k = 0; k < VKR_VS_COUNT; k++)
      {
         sprintf(what, "vertex %d, folded %d", k, cfg.folded);
         words = vkr_write_vertex(&module_, &cfg, k, &count);
            validate(words, count, what);
      }
   }
   cfg.folded = cfg.writers = 0;
   for (bits = 0; bits < 8; bits++)
   {
      cfg.fragment_depth_write = (bits & 1) != 0;
      cfg.n64_depth_compare    = (bits & 2) != 0;
      cfg.three_point          = (bits & 4) != 0;
      for (k = 0; k < VKR_FS_COUNT; k++)
      {
         char what[32];
         sprintf(what, "special %d bits %u", k, bits);
         words = vkr_write_special(&module_, &cfg, k, &count);
            validate(words, count, what);
      }
   }

   spv_free(&module_);
   remove("spirv_check.spv");
   if (failures)
   {
      printf("gliden64 spirv: %u of %u failed\n", failures, checked);
      return 1;
   }
   printf("gliden64 spirv: %u modules ok\n", checked);
   return 0;
}
