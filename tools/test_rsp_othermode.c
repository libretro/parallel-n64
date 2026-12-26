/* test_rsp_othermode -- the bits G_SETOTHERMODE_H and _L clear.
 *
 *  - Graphics/RSP/rsp_othermode.h gives, for every length and place a command
 *    can hold, what the microcodes' own instructions do, run here one by one
 *    on the RSP's registers;
 *  - and for what the SDK's macros write, the field they name.
 *
 * Built by `make check-core` (top-level Makefile). Exit status 0 on pass.
 */
#include <stdint.h>
#include <stdio.h>

#include "../Graphics/RSP/rsp_othermode.h"

/* The RSP's shifts: by the register's low five bits, a place at a time */
static uint32_t sllv(uint32_t v, uint32_t by)
{
   for (by &= 31; by; by--)
      v += v;
   return v;
}

static uint32_t srlv(uint32_t v, uint32_t by)
{
   for (by &= 31; by; by--)
      v /= 2;
   return v;
}

static uint32_t srav(uint32_t v, uint32_t by)
{
   for (by &= 31; by; by--)
      v = v / 2 + (v & 0x80000000u);
   return v;
}

/* Fast3D: lbu length; lbu place; addi 1; sllv; addi -1; sllv */
static uint32_t f3d(uint32_t w0)
{
   uint32_t v = sllv(1, w0 & 0xff);
   v += 0xffffffffu;
   return sllv(v, (w0 >> 8) & 0xff);
}

/* F3DEX2: lui 0x8000; srav by the command; srl 8; srlv */
static uint32_t f3dex2(uint32_t w0)
{
   return srlv(srav(0x80000000u, w0), w0 >> 8);
}

int main(void)
{
   uint32_t i, sft, len;
   int failures = 0;

   for (i = 0; i < 0x10000; i++)
   {
      if (rsp_othermode_mask_f3d(0xba000000u | i) != f3d(0xba000000u | i))
      {
         if (failures++ < 8)
            printf("F3D, %04x: %08x, not %08x\n", (unsigned)i,
                  (unsigned)rsp_othermode_mask_f3d(0xba000000u | i), (unsigned)f3d(0xba000000u | i));
      }
      if (rsp_othermode_mask_f3dex2(0xe3000000u | i) != f3dex2(0xe3000000u | i))
      {
         if (failures++ < 8)
            printf("F3DEX2, %04x: %08x, not %08x\n", (unsigned)i,
                  (unsigned)rsp_othermode_mask_f3dex2(0xe3000000u | i), (unsigned)f3dex2(0xe3000000u | i));
      }
   }
   for (len = 1; len <= 32; len++)
      for (sft = 0; sft + len <= 32; sft++)
      {
         uint32_t field = 0;
         for (i = sft; i < sft + len; i++)
            field |= (uint32_t)1 << i;
         if (rsp_othermode_mask_f3dex2(0xe3000000u | (32 - sft - len) << 8 | (len - 1)) != field)
         {
            printf("F3DEX2, %u bits at %u\n", (unsigned)len, (unsigned)sft);
            failures++;
         }
         /* (of 32 bits, none) */
         if (rsp_othermode_mask_f3d(0xba000000u | sft << 8 | len) != (len == 32 ? 0 : field))
         {
            printf("F3D, %u bits at %u\n", (unsigned)len, (unsigned)sft);
            failures++;
         }
      }
   if (failures)
      printf("test_rsp_othermode: %d wrong\n", failures);
   else
      printf("test_rsp_othermode: all checks passed\n");
   return failures ? 1 : 0;
}
