/* test_rsp_s2dex -- what S2DEX has done already, and the lists it runs where
 * it has not (Graphics/RSP/rsp_s2dex.h).
 *
 *  - a texture or a list is done once, by the flag under its mask;
 *  - a place a list makes up stays within the four words;
 *  - G_SELECT_DL's address is of both commands, and a texture rectangle is
 *    not taken for one;
 *  - an object's place, size and first texel, by the render modes (compared
 *    with Angrylion's pixels in tools/ci/s2dex_images.py);
 *  - S2DEX is told by its name alone, within RDRAM.
 *
 * C89. */
#include <stdio.h>
#include <string.h>

#include "../Graphics/RSP/rsp_s2dex.h"

static int failed;

#define CHECK(c) do { if (!(c)) { printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); failed++; } } while (0)

/* 8 texels at @place, one to a pixel */
static int axis_is(enum rsp_s2dex_object kind, uint32_t mode, float place, int flip, float trans, float base,
      float from, float to, float first, float step)
{
   struct rsp_s2dex_axis a;
   rsp_s2dex_axis(&a, kind, mode, place, 1.0f, 8.0f, flip, trans, base);
   if (a.from == from && a.to == to && a.first == first && a.step == step)
      return 1;
   printf("  %g to %g, from %g by %g\n", a.from, a.to, a.first, a.step);
   return 0;
}

static void objects(void)
{
   const enum rsp_s2dex_object rect = RSP_S2DEX_RECTANGLE, sprite = RSP_S2DEX_SPRITE;
   const float last = 1.0f / 32.0f;

   CHECK(axis_is(rect, 0, 40.0f, 0, 9.0f, 3.0f, 40.0f, 48.0f, 0.0f, 1.0f));
   CHECK(axis_is(rect, 0, 40.5f, 0, 0.0f, 1.0f, 40.0f, 48.0f, 0.0f, 1.0f));
   CHECK(axis_is(rect, 0, 40.75f, 0, 0.0f, 1.0f, 41.0f, 49.0f, 0.0f, 1.0f));
   CHECK(axis_is(rect, 0, -0.5f, 0, 0.0f, 1.0f, -1.0f, 7.0f, 0.0f, 1.0f));
   CHECK(axis_is(rect, 0, 40.0f, 1, 0.0f, 1.0f, 40.0f, 48.0f, 8.0f - last, -1.0f));
   CHECK(axis_is(rect, 0x10, 40.0f, 0, 0.0f, 1.0f, 40.0f, 47.0f, 0.5f, 1.0f));
   CHECK(axis_is(rect, 0x20, 40.0f, 0, 0.0f, 1.0f, 40.0f, 46.0f, 1.0f, 1.0f));
   CHECK(axis_is(rect, 0x30, 40.0f, 0, 0.0f, 1.0f, 40.0f, 45.0f, 1.5f, 1.0f));
   CHECK(axis_is(rect, 0x40, 40.0f, 0, 0.0f, 1.0f, 40.0f, 48.375f, 0.0f, 1.0f));
   CHECK(axis_is(rect, 0x08, 40.5f, 0, 0.0f, 1.0f, 40.5f, 48.5f, 0.0f, 1.0f));
   CHECK(axis_is(rect, 0x18, 40.0f, 0, 0.0f, 1.0f, 40.5f, 47.5f, 0.5f, 1.0f));
   CHECK(axis_is(RSP_S2DEX_RECTANGLE_R, 0, 20.0f, 0, 3.75f, 2.0f, 14.0f, 18.0f, 0.0f, 2.0f));
   CHECK(axis_is(sprite, 0, 40.5f, 0, 9.0f, 3.0f, 40.5f, 48.5f, 0.0f, 1.0f));
   CHECK(axis_is(sprite, 0x08, 40.0f, 0, 0.0f, 1.0f, 40.0f, 48.0f, -0.5f, 1.0f));
   CHECK(rsp_s2dex_place(0, 3.75f) == 4.0f && rsp_s2dex_place(0, -3.5f) == -4.0f && rsp_s2dex_place(8, 3.75f) == 3.75f);
}

static void name(uint8_t *ram, uint32_t at, const char *text)
{
   for (; *text; text++, at++)
      ram[at ^ 3] = (uint8_t)*text;
}

static void names(void)
{
   static uint32_t words[0x400];
   uint8_t *ram = (uint8_t*)words;

   CHECK(!rsp_s2dex_named(words, sizeof(words), 0x80000000u));
   name(ram, 0x100, "RSP Gfx ucode S2DEX       fifo 2.05");
   CHECK(rsp_s2dex_named(words, sizeof(words), 0x80000000u) && rsp_s2dex_named(words, sizeof(words), 0x100));
   CHECK(!rsp_s2dex_named(words, sizeof(words), 0x104) && !rsp_s2dex_named(words, sizeof(words), 0x804));
   /* the first of them is the microcode's own */
   name(ram, 0x20, "RSP Gfx ucode F3DEX       fifo 2.05");
   CHECK(!rsp_s2dex_named(words, sizeof(words), 0));
   CHECK(!rsp_s2dex_named(words, 0x100, 0));
}

/* the row a background starts with, of 1/32 */
static void background_rows(void)
{
   /* y, imageYorig, scale: row, of an image of 40 */
   static const int32_t rows[][4] = {
      { 100, 0, 1024, 96 }, { 100, 100, 1024, 96 }, { 131, 100, 1024, 96 }, { 132, 100, 1024, 128 },
      { 24, 0, 512, 16 }, { 120, 0, 512, 112 }, { 296, 48, 512, 272 }, { 234, 0, 768, 216 },
      { 100, 0, 2048, 64 }, { 100, -96, 512, 96 }, { 8, -96, 512, 0 }, { 0, -40, 1024, 40 * 32 - 32 },
      { 40 * 32 + 70, 0, 1024, 64 }, { 70, 200, 512, 64 }, { 70, (int32_t)0x80000000, 512, 64 } };
   unsigned i;

   for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
      CHECK(rsp_s2dex_bg_row(rows[i][0], rows[i][1], rows[i][2], 40 * 32) == (uint32_t)rows[i][3]);
}

/* what a GPU reads for each of the RDP's pixels: the texel it takes, or, if
 * filtered, what it weighs, on average over the pixel's own */
static void background_axes(void)
{
   static const float steps[] = { 1.0f, 0.5f, 0.25f, 0.75f };
   uint32_t n;

   for (n = 0; n < 4 * 32 * 2 * 4; n++)
   {
      const float step  = steps[n & 3], first = 7.0f + ((n >> 2) & 31) / 32.0f, scale = (float)(1 << (n >> 8 & 3));
      const int   flip  = (n >> 7) & 1;
      const float size  = 24.0f, end = first + size * step;
      float from, to;
      int x;

      rsp_s2dex_bg_axis(first, size, step, flip, 1, scale, &from, &to);
      for (x = 0; x < 24; x++)
      {
         /* at the first of its pixels */
         const float gpu  = from + (to - from) * (x + 0.5f / scale) / size;
         const float rdp  = flip ? end - x * step : first + x * step;
         CHECK((int)gpu == (flip && rdp == (float)(int)rdp ? (int)rdp - 1 : (int)rdp));
      }
      rsp_s2dex_bg_axis(first, size, step, flip, 0, scale, &from, &to);
      for (x = 0; x < 24; x++)
      {
         const float gpu  = from + (to - from) * (x + 0.5f) / size - 0.5f;
         const float rdp  = flip ? end - 1.0f - x * step : first + x * step;
         CHECK(gpu - rdp < 0.001f && rdp - gpu < 0.001f);
      }
      if (failed)
         return;
   }
}

/* every quarter of a pixel of a frame, in one piece of it alone and there as
 * far on in the image as the frame's first is by the scale */
static void backgrounds(void)
{
   static const uint32_t scales[] = { 1024, 512, 2048, 700, 1500 };
   uint32_t n, seed = 1;

   for (n = 0; n < 200000; n++)
   {
      const uint32_t scale = scales[n % 5], scaled = scale != 1024 || (n & 8), flip = (n >> 4) & 1;
      const uint32_t wide  = 32 * (1 + (seed >> 8) % 40), high = 4 * (1 + (seed >> 16) % 60);
      const uint32_t x     = (seed >> 4) % (wide * 12), y = 32 * ((seed >> 20) % 300);
      const uint32_t w     = 1 + (seed >> 6) % 1280, h = 4 * (1 + (seed >> 12) % 240);
      const uint32_t left  = (uint32_t)(-40) & 0xffff;
      uint32_t bg[10], piece[10], k, at = 0, drawn = w, shift = 0, start_x = x, start_y;

      seed = seed * 1664525u + 1013904223u;
      memset(bg, 0x5a, sizeof(bg));
      bg[0] = x << 16 | wide;
      bg[1] = left << 16 | w;
      bg[2] = y << 16 | high;
      bg[3] = 8u << 16 | h;
      bg[6] = flip;
      bg[7] = scale << 16 | scale;
      bg[8] = (seed >> 3) % 700;
      start_y = scaled ? rsp_s2dex_bg_row(y, (int32_t)bg[8], scale, high * 8) : y;
      if (!scaled)
         start_x &= ~31u;
      if (scaled && w > wide * 1024 / scale)
      {
         drawn = wide * 1024 / scale;
         shift = flip ? w - drawn : 0;
      }
      for (k = 0; rsp_s2dex_bg_piece(piece, bg, k, scaled); k++)
      {
         const uint32_t width = piece[1] & 0xffff, from = piece[0] >> 16;
         const uint32_t all   = start_x + at * scale / 128;
         const int      place = (int16_t)(piece[1] >> 16) + 40 - (int)shift;

         CHECK(width && place == (int)(flip ? drawn - at - width : at));
         CHECK((piece[0] & 0xffff) == wide && from < wide * 8 && all - all / (wide * 8) * (wide * 8) == from);
         CHECK(piece[2] >> 16 == (start_y + 32 * (all / (wide * 8))) % (high * 8) && (piece[2] & 0xffff) == high);
         CHECK(piece[3] >> 16 == 8 && (piece[3] & 0xffff) == (scaled && h > high * 1024 / scale ? high * 1024 / scale : h));
         CHECK(!memcmp(piece + 4, bg + 4, 6 * sizeof(*bg)));
         /* whole pixels, but for the frame's last, that start within the image */
         CHECK(at % 4 == 0 && from + (width - 1) / 4 * scale / 32 < wide * 8);
         at += width;
      }
      CHECK(at == drawn);
      if (failed)
         return;
   }

   /* what has no size is left to who draws it, once */
   {
      uint32_t bg[10] = { 0 }, piece[10];
      CHECK(rsp_s2dex_bg_piece(piece, bg, 0, 1) && !rsp_s2dex_bg_piece(piece, bg, 1, 1));
   }
}

int main(void)
{
   /* the four, and a word each side that is no-one's */
   uint32_t words[6];
   uint32_t *status = words + 1;
   uint32_t place;

   memset(words, 0xa5, sizeof(words));
   rsp_s2dex_reset_status(status);
   CHECK(words[0] == 0xa5a5a5a5u && words[5] == 0xa5a5a5a5u);
   CHECK(!status[0] && !status[1] && !status[2] && !status[3]);

   CHECK(!rsp_s2dex_done(status, 4, 0x12, 0xff));
   CHECK(status[1] == 0x12);
   CHECK(rsp_s2dex_done(status, 4, 0x12, 0xff));
   /* bits beside the mask stay, and a flag's are not kept */
   CHECK(!rsp_s2dex_done(status, 4, 0x3400, 0xff00));
   CHECK(status[1] == 0x3412);
   CHECK(!rsp_s2dex_done(status, 4, 0xff0056, 0xff));
   CHECK(status[1] == 0x3456);
   rsp_s2dex_set_status(status, 4, 7);
   CHECK(status[1] == 7 && !status[0] && !status[2] && !status[3]);
   /* no mask: nothing is asked */
   CHECK(rsp_s2dex_done(status, 0, 0, 0));

   for (place = 0; place < 0x10000; place += 3)
   {
      rsp_s2dex_set_status(status, place, place);
      CHECK(status[(place >> 2) & 3] == place);
      CHECK(rsp_s2dex_done(status, place, place, 0xffffffffu));
   }
   CHECK(words[0] == 0xa5a5a5a5u && words[5] == 0xa5a5a5a5u);

   /* a list: S2DEX 1.x's number, S2DEX2's, and a texture rectangle's halves */
   CHECK(rsp_s2dex_selects(0xb0000020u, 0) && !rsp_s2dex_selects(0xb0000020u, 1));
   CHECK(rsp_s2dex_selects(0x04000020u, 1) && !rsp_s2dex_selects(0x04000020u, 0));
   CHECK(!rsp_s2dex_selects(0xb4000000u, 0) && !rsp_s2dex_selects(0xe1000000u, 1));

   rsp_s2dex_reset_status(status);
   CHECK(rsp_s2dex_select(status, 0xe4083340u, 5, 0xb0010620u, 0xffff) == 0x06203340u);
   CHECK(status[2] == 5);
   CHECK(rsp_s2dex_select(status, 0xe4083340u, 5, 0xb0010620u, 0xffff) == 0);
   CHECK(rsp_s2dex_select(status, 0xe4083340u, 6, 0xb0010620u, 0xffff) == 0x06203340u);

   objects();
   background_rows();
   background_axes();
   backgrounds();
   names();
   printf(failed ? "rsp s2dex: FAILED\n" : "rsp s2dex: ok\n");
   return failed != 0;
}
