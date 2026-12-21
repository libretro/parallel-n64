/* Every shader the renderers write, as D3D11 DXBC and as D3D12 DXIL: what
 * test_gliden64_spirv checks as SPIR-V goes through spv_dxbc.c and
 * spv_dxil.c. Each DXBC container is checked by a DXBC reader
 * (DX_CHECK_DXBC, a command given the file's name: tools/ci/dxbc_check.sh,
 * dxbc-spirv then spirv-val), each DXIL container by Microsoft's validator
 * (DX_CHECK_DXIL: tools/ci/dxil_check.sh, DirectXShaderCompiler's dxv).
 * Interlock is left out: the D3D renderers do not use it. The container
 * digest is held to DirectXShaderCompiler's. C89. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vk_spirv.h>
#include <vk_shaders.h>
#include "../mupen64plus-video-glide64/src/Glitch64/glitch64_vk_shaders.h"
#include "../mupen64plus-video-rice/src/RiceVkShaders.h"
#include "../mupen64plus-video-gln64/src/gln64VkShaders.h"
#include "../mupen64plus-video-gliden64/src/Graphics/D3DContext/dx_shader.h"
#include "../mupen64plus-video-gliden64/src/Graphics/D3DContext/dx_quads.h"

static spv_module  module_;
static void       *scratch_, *dxil_scratch_;
static dx_blob     blob_;
static dx_bindings bind_;
static unsigned    checked, failures;
static const char *check_cmd, *check_dxil_cmd;

/* a container written to @file and read by @cmd; 0 when it passes */
static int read_back(const char *cmd, const char *file, const dx_blob *blob, const char *what,
      const uint32_t *words, unsigned count)
{
   char line[512];
   FILE *f = fopen(file, "wb");
   if (!f)
   {
      printf("FAIL cannot write\n");
      return 1;
   }
   fwrite(blob->data, 1, blob->size, f);
   fclose(f);
   sprintf(line, "%s %s", cmd, file);
   if (system(line) == 0)
      return 0;
   printf("FAIL %s (%s)\n", what, file);
   sprintf(line, "cp %s dx_failed_%u_%s", file, failures + 1, file);
   if (failures < 8 && system(line) != 0)
      printf("could not keep it\n");
   f = fopen("dx_failed.spv", "wb");
   if (f)
   {
      fwrite(words, 4, count, f);
      fclose(f);
   }
   return 1;
}

static void check(const uint32_t *words, unsigned count, const char *what)
{
   int bad = 0;
   checked++;
   if (!words)
   {
      printf("FAIL %s: SPIR-V did not fit\n", what);
      failures++;
      return;
   }
   if (dxbc_from_spirv(scratch_, words, count, &bind_, &blob_))
   {
      printf("FAIL %s: not translated to DXBC (refused at line %d)\n", what, dxbc_refused_at(scratch_));
      bad = 1;
   }
   else if (check_cmd)
      bad = read_back(check_cmd, "dx_check.dxbc", &blob_, what, words, count);
   if (dxil_from_spirv(dxil_scratch_, words, count, &bind_, &blob_))
   {
      printf("FAIL %s: not translated to DXIL (refused at line %d)\n", what, dxil_refused_at(dxil_scratch_));
      bad = 1;
   }
   else if (check_dxil_cmd)
      bad |= read_back(check_dxil_cmd, "dx_check.dxil", &blob_, what, words, count);
   if (bad)
   {
      FILE *f = fopen("dx_failed.spv", "wb");
      if (f)
      {
         fwrite(words, 4, count, f);
         fclose(f);
      }
      failures++;
   }
}

/* The digest against DirectXShaderCompiler's ComputeHashRetail, over
 * bytes i * 7 + 3 after the header: lengths ending in one block's
 * padding, needing a second for it, and several blocks long. */
static int digest_ok(void)
{
   static const struct { unsigned size; uint8_t digest[16]; } want[3] = {
      {75,{0xdd,0x57,0x71,0x1e,0x3e,0x12,0xfe,0x7e,0x84,0xc2,0xf4,0x7e,0xde,0x42,0x66,0x41}},
      {84,{0xc1,0xf5,0x4b,0x1b,0x56,0x4c,0x9a,0xd3,0x15,0xe1,0x6f,0x47,0xb5,0xff,0xcb,0x18}},
      {300,{0x08,0xdd,0x78,0xa2,0x42,0xc4,0x0f,0xa0,0x65,0x0c,0x7a,0x81,0x48,0xbc,0x84,0xb9}}
   };
   uint8_t buf[300];
   unsigned i, k;
   for (k = 0; k < 3; k++)
   {
      for (i = 0; i < sizeof(buf); i++)
         buf[i] = (uint8_t)(i * 7 + 3);
      dx_container_digest(buf, want[k].size);
      if (memcmp(buf + 4, want[k].digest, 16))
      {
         printf("FAIL container digest of %u bytes\n", want[k].size);
         return 0;
      }
   }
   return 1;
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

   randoms   = argc > 1 ? atoi(argv[1]) : 40;
   if (!digest_ok())
      return 1;
   check_cmd = getenv("DX_CHECK_DXBC");
   check_dxil_cmd = getenv("DX_CHECK_DXIL");
   if (!spv_init(&module_))
      return 1;
   scratch_ = malloc(dxbc_scratch_size());
   dxil_scratch_ = malloc(dxil_scratch_size());
   if (!scratch_ || !dxil_scratch_)
      return 1;

   memset(&bind_, DX_NONE, sizeof(bind_));
   for (k = 0; k < DX_MAX_BINDINGS; k++)
   {
      bind_.srv[k]     = (uint8_t)k;
      bind_.sampler[k] = (uint8_t)k;
      bind_.uav[k]     = (uint8_t)(1 + k);
   }
   bind_.cbv[0]   = 1;
   bind_.push_cbv = 0;
   bind_.flip_cbv = 2;

   memset(&cfg, 0, sizeof(cfg));
   cfg.noise_width  = 640;
   cfg.noise_height = 580;

   words = glitch64_vk_vertex(&module_, &count);
   check(words, count, "glitch64 vertex");
   words = glitch64_vk_fragment(&module_, 0, NULL, &count);
   check(words, count, "glitch64 combiner");
   words = glitch64_vk_fragment(&module_, 1, NULL, &count);
   check(words, count, "glitch64 depth image");
   words = rice_vk_vertex(&module_, &count);
   check(words, count, "rice vertex");
   words = rice_vk_fragment(&module_, &count);
   check(words, count, "rice combiner");
   words = gln64_vk_vertex(&module_, 0, &count);
   check(words, count, "gln64 vertex");
   words = gln64_vk_vertex(&module_, 1, &count);
   check(words, count, "gln64 vertex, zhack");
   words = gln64_vk_fragment(&module_, &count);
   check(words, count, "gln64 combiner");
   for (i = 0; i < randoms; i++)
   {
      int key[G64VK_KEY_WORDS];
      char what[64];
      for (k = 0; k < 16; k++)
         key[k] = rnd(GLITCH64_IN_COUNT);
      key[16] = rnd(1 << 10) & ~G64VK_COPY;
      sprintf(what, "glitch64 own combiner %d", i);
      words = glitch64_vk_fragment(&module_, 0, key, &count);
      check(words, count, what);
   }
   for (i = 0; i < randoms; i++)
   {
      int key[GLN64_VK_KEY];
      char what[64];
      for (k = 0; k < 16; k++)
         key[k] = rnd(GLN64_VK_INPUTS);
      key[16] = rnd(1 << 8);
      sprintf(what, "gln64 own combiner %d", i);
      words = gln64_vk_fragment_own(&module_, key, &count);
      check(words, count, what);
   }
   for (i = 0; i < randoms; i++)
   {
      int key[RICE_VK_KEY];
      char what[64];
      for (k = 0; k < 16; k++)
         key[k] = rnd(2 * RICE_VK_INPUTS);
      key[16] = rnd(1 << 8) | (rnd(2) ? RICE_VK_FOG : 0) | (rnd(2) ? RICE_VK_ALPHA : 0);
      sprintf(what, "rice own combiner %d", i);
      words = rice_vk_fragment_own(&module_, key, &count);
      check(words, count, what);
   }

   for (bits = 0; bits < 32; bits++)
   {
      cfg.legacy_blending      = (bits & 1) != 0;
      cfg.noise                = (bits & 2) != 0;
      cfg.fragment_depth_write = (bits & 4) != 0;
      cfg.n64_depth_compare    = (bits & 8) != 0;
      cfg.enable_lod           = (bits & 16) != 0;
      cfg.interlock            = 0;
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
            check(words, count, what);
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
      cfg.fragment_depth_write = rnd(2);
      cfg.n64_depth_compare    = rnd(2);
      cfg.enable_lod           = rnd(2);
      cfg.filter_mode          = rnd(4);
      cfg.three_point          = (cfg.filter_mode & 1) == 0;
      cfg.interlock            = 0;
      sprintf(what, "combiner %d", i);
      words = vkr_write_combiner(&module_, &cfg, &desc, 0, &count);
      check(words, count, what);
   }

   for (k = 0; k < VKR_VS_COUNT; k++)
   {
      char what[32];
      sprintf(what, "vertex %d", k);
      words = vkr_write_vertex(&module_, &cfg, k, &count);
      check(words, count, what);
   }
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
         check(words, count, what);
      }
   }

   /* the D3D renderers' own */
   for (k = 0; k < DXQ_COUNT; k++)
   {
      unsigned samples;
      for (samples = 1; samples <= (k == DXQ_FS_COLOR_RESOLVE ? 8u : 1u); samples <<= 1)
      {
         char what[48];
         sprintf(what, "d3d quad shader %d, %u samples", k, samples);
         words = dxq_write(&module_, k, samples, &count);
         check(words, count, what);
      }
   }

   /* and the motion pass for a frontend's temporal upscaler */
   for (k = 0; k < 2; k++)
   {
      words = dxq_write_motion(&module_, k, &count);
      check(words, count, k ? "d3d motion fragment shader" : "d3d motion vertex shader");
   }

   spv_free(&module_);
   dx_blob_free(&blob_);
   free(scratch_);
   free(dxil_scratch_);
   remove("dx_check.dxbc");
   remove("dx_check.dxil");
   if (failures)
   {
      printf("dx shaders: %u of %u failed\n", failures, checked);
      return 1;
   }
   printf("dx shaders: %u translated to DXBC (%s) and DXIL (%s)\n", checked,
         check_cmd ? "read back" : "not read back", check_dxil_cmd ? "validated" : "not validated");
   return 0;
}
