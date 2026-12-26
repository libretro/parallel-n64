/* parallel-RDP's shaders as D3D12 DXIL: every module of the shader bank
 * that a D3D12 renderer would use (the video interface's vertex and pixel
 * shaders, and the compute shaders written without 8- and 16-bit storage
 * or subgroup operations, which DXIL of shader model 6.0 has none of) is
 * translated by spvg_dxil.c, as are the four shaders outside the bank
 * (the temporal upscaler's, and the VI's folded scale pass), and, where
 * DX_CHECK_DXIL names a checker (tools/ci/dxil_check.sh: Microsoft's
 * validator, then dxil-spirv and spirv-val), checked by it.
 *
 *   test_rdp_dxil            every usable module, default specialization
 *
 * A module the translator refuses fails, with the line that refused and
 * the SPIR-V opcode it was at. C89. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../mupen64plus-video-paraLLEl/parallel-rdp/parallel-rdp/shaders/slangmosh.h"
#include "../mupen64plus-video-paraLLEl/parallel-rdp/parallel-rdp/upscaler_shaders.h"
#include "../mupen64plus-video-paraLLEl/parallel-rdp/d3d12/vk_on_d3d12_shaders.h"
#include "../mupen64plus-video-gliden64/src/Graphics/D3DContext/spvg_dxil.h"

/* A module's end: the next module's magic at an instruction's start. */
static unsigned module_words(const uint32_t *w, unsigned left, int *usable)
{
   unsigned at = 5;
   *usable = 1;
   while (at < left && w[at] != 0x07230203u)
   {
      const unsigned op = w[at] & 0xffffu, count = w[at] >> 16;
      if (!count)
         break;
      /* Capability: Shader and SampledBuffer are all DXIL can do here */
      if (op == 17 && w[at + 1] != 1 && w[at + 1] != 46)
         *usable = 0;
      at += count;
   }
   return at;
}

static void *scratch;
static dx_blob blob;
static unsigned translated, failures;

static void one(const uint32_t *words, unsigned count, const char *what, unsigned at)
{
   const char *check = getenv("DX_CHECK_DXIL");
   unsigned opcode = 0;
   if (spvg_dxil_from_spirv(scratch, words, count, NULL, 0, 0, &blob))
   {
      const int line = spvg_refused_at(scratch, &opcode);
      printf("FAIL %s at %u (%u words): refused at line %d, opcode %u\n", what, at, count, line, opcode);
      failures++;
      return;
   }
   translated++;
   if (check)
   {
      char cmd[1024];
      FILE *f = fopen("rdp_check.dxil", "wb");
      if (!f)
      {
         failures++;
         return;
      }
      fwrite(blob.data, 1, blob.size, f);
      fclose(f);
      sprintf(cmd, "%s rdp_check.dxil", check);
      if (system(cmd) != 0)
      {
         printf("FAIL %s at %u (%u words, %u bytes of DXIL): the checker refused it\n", what, at, count,
               (unsigned)blob.size);
         sprintf(cmd, "cp rdp_check.dxil rdp_failed_%u.dxil", at);
         if (failures < 4 && system(cmd) != 0)
            printf("could not keep it\n");
         failures++;
      }
   }
}

int main(void)
{
   const unsigned total = (unsigned)(sizeof(spirv_bank) / sizeof(spirv_bank[0]));
   unsigned at = 0, modules = 0;

   scratch = malloc(spvg_scratch_size());
   if (!scratch)
      return 1;
   (void)reflection_bank;
   while (at < total)
   {
      int usable;
      const unsigned words = module_words(spirv_bank + at, total - at, &usable);
      modules++;
      if (usable)
         one(spirv_bank + at, words, "module", at);
      at += words;
   }
   /* the shaders outside the bank */
   one(upscaler_color_comp, (unsigned)(sizeof(upscaler_color_comp) / 4), "upscaler_color.comp", 0);
   one(upscaler_motion_vert, (unsigned)(sizeof(upscaler_motion_vert) / 4), "upscaler_motion.vert", 0);
   one(upscaler_motion_frag, (unsigned)(sizeof(upscaler_motion_frag) / 4), "upscaler_motion.frag", 0);
   one(vi_scale_fold_frag, (unsigned)(sizeof(vi_scale_fold_frag) / 4), "vi_scale_fold.frag", 0);
   one(upscaler_outline_vert, (unsigned)(sizeof(upscaler_outline_vert) / 4), "upscaler_outline.vert", 0);
   one(upscaler_writer_frag, (unsigned)(sizeof(upscaler_writer_frag) / 4), "upscaler_writer.frag", 0);
   one(upscaler_seen_frag, (unsigned)(sizeof(upscaler_seen_frag) / 4), "upscaler_seen.frag", 0);
   one(upscaler_steps_frag, (unsigned)(sizeof(upscaler_steps_frag) / 4), "upscaler_steps.frag", 0);
   one(upscaler_beside_frag, (unsigned)(sizeof(upscaler_beside_frag) / 4), "upscaler_beside.frag", 0);
   /* what vk_on_d3d12.c draws vkCmdBlitImage with */
   one(vkd12_blit_vert, (unsigned)(sizeof(vkd12_blit_vert) / 4), "blit.vert", 0);
   one(vkd12_blit_frag, (unsigned)(sizeof(vkd12_blit_frag) / 4), "blit.frag", 0);
   remove("rdp_check.dxil");
   dx_blob_free(&blob);
   free(scratch);
   printf("rdp dxil: %u modules in the bank and 9 outside it, %u translated (%s), %u failed\n", modules, translated,
         getenv("DX_CHECK_DXIL") ? "checked" : "not checked", failures);
   return failures != 0;
}
