/* test_rsp_othermode -- the bits G_SETOTHERMODE_H and _L clear.
 *
 *  - Graphics/RSP/rsp_othermode.h gives, for every length and place a command
 *    can hold, what the microcodes' own instructions do, run here one by one
 *    on the RSP's registers;
 *  - and for what the SDK's macros write, the field they name;
 *
 *  - S2DEX's is Fast3D's, but for all 32 bits;
 *  - Fast3D's own copy of the modes starts as the microcode's data has it, or
 *    as Fast3D's does where that has none, or lies outside RDRAM.
 *
 * Built by `make check-core` (top-level Makefile). Exit status 0 on pass.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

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
         if (rsp_othermode_mask_s2dex(0xba000000u | sft << 8 | len) != field)
         {
            printf("S2DEX, %u bits at %u\n", (unsigned)len, (unsigned)sft);
            failures++;
         }
      }
   for (i = 0; i < 5; i++)
   {
      /* at 0x118; at 0xb8; both; nowhere; at 0x118, past the end */
      static const uint32_t want[5] = { 0xef111111u, 0xef222222u, 0xef111111u, 0xef080cffu, 0xef080cffu };
      uint32_t ram[0x200];
      struct rsp_othermode own;
      const uint32_t data = i == 4 ? 0x6ecu : 0x200u;
      memset(ram, 0, sizeof(ram));
      if (i == 0 || i == 2)
      {
         ram[(data + 0x118) / 4] = 0xef111111u;
         ram[(data + 0x11c) / 4] = 7;
      }
      if (i == 1 || i == 2)
         ram[(data + 0xb8) / 4] = 0xef222222u;
      rsp_othermode_start(&own, ram, sizeof(ram), 0x80000000u | data);
      if (own.h != want[i] || own.l != (i == 0 || i == 2 ? 7u : 0u))
      {
         printf("the copy at start, %u: %08x %08x\n", (unsigned)i, (unsigned)own.h, (unsigned)own.l);
         failures++;
      }
   }
   if (failures)
      printf("test_rsp_othermode: %d wrong\n", failures);
   else
      printf("test_rsp_othermode: all checks passed\n");
   return failures ? 1 : 0;
}
