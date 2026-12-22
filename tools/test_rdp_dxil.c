/* parallel-RDP's compute shaders as D3D12 DXIL: every module of the
 * shader bank that a D3D12 renderer would use (compute, and written
 * without 8- and 16-bit storage or subgroup operations, which DXIL of
 * shader model 6.0 has none of) is translated by spvg_dxil.c and, where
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
#include "../mupen64plus-video-gliden64/src/Graphics/D3DContext/spvg_dxil.h"

/* A module's end: the next module's magic at an instruction's start. */
static unsigned module_words(const uint32_t *w, unsigned left, int *compute, int *usable)
{
   unsigned at = 5;
   *compute = 0;
   *usable = 1;
   while (at < left && w[at] != 0x07230203u)
   {
      const unsigned op = w[at] & 0xffffu, count = w[at] >> 16;
      if (!count)
         break;
      if (op == 15 && w[at + 1] == 5)
         *compute = 1;
      /* Capability: Shader and SampledBuffer are all DXIL can do here */
      if (op == 17 && w[at + 1] != 1 && w[at + 1] != 46)
         *usable = 0;
      at += count;
   }
   return at;
}

int main(void)
{
   const unsigned total = (unsigned)(sizeof(spirv_bank) / sizeof(spirv_bank[0]));
   const char *check = getenv("DX_CHECK_DXIL");
   void *scratch = malloc(spvg_scratch_size());
   dx_blob blob;
   unsigned at = 0, modules = 0, translated = 0, failures = 0;

   memset(&blob, 0, sizeof(blob));
   if (!scratch)
      return 1;
   (void)reflection_bank;
   while (at < total)
   {
      int compute, usable;
      const unsigned words = module_words(spirv_bank + at, total - at, &compute, &usable);
      modules++;
      if (compute && usable)
      {
         unsigned opcode = 0;
         if (spvg_dxil_from_spirv(scratch, spirv_bank + at, words, NULL, 0, &blob))
         {
            const int line = spvg_refused_at(scratch, &opcode);
            printf("FAIL module at %u (%u words): refused at line %d, opcode %u\n", at, words, line, opcode);
            failures++;
         }
         else
         {
            translated++;
            if (check)
            {
               char cmd[1024];
               FILE *f = fopen("rdp_check.dxil", "wb");
               if (!f)
                  return 1;
               fwrite(blob.data, 1, blob.size, f);
               fclose(f);
               sprintf(cmd, "%s rdp_check.dxil", check);
               if (system(cmd) != 0)
               {
                  printf("FAIL module at %u (%u words, %u bytes of DXIL): the checker refused it\n", at, words,
                        (unsigned)blob.size);
                  sprintf(cmd, "cp rdp_check.dxil rdp_failed_%u.dxil", at);
                  if (failures < 4 && system(cmd) != 0)
                     printf("could not keep it\n");
                  failures++;
               }
            }
         }
      }
      at += words;
   }
   remove("rdp_check.dxil");
   dx_blob_free(&blob);
   free(scratch);
   printf("rdp dxil: %u modules in the bank, %u translated (%s), %u failed\n", modules, translated,
         check ? "checked" : "not checked", failures);
   return failures != 0;
}
