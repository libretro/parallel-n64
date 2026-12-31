/* The images a list draws to beside the picture (Graphics/RDP/rdp_images.h):
 * which color images are, what of them a tile is of once loaded, by tiles and
 * by blocks, and when they are no more: another image, the picture or the CPU
 * written over them, the scale changed, more of them than are kept.
 *
 * Built and run by the check-core target. */
#include <stdio.h>
#include <string.h>

#include "../Graphics/GBI.h"
#include "../Graphics/RDP/rdp_images.h"

#define RDRAM 0x100000
static uint32_t memory[RDRAM / 4];
static const uint8_t *rdram = (const uint8_t*)memory;
static int failures, live, enters, clears, leaves;

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); failures++; } } while (0)

static unsigned pixels(float n, float scale) { return (unsigned)(n * scale); }
static unsigned make(unsigned index, const rdp_image *image) { (void)image; live++; return index + 1; }
static void drop(unsigned index, rdp_image *image) { (void)index; (void)image; live--; }
static void enter(rdp_image *image, bool clear) { (void)image; enters++; clears += clear; }
static void leave(void) { leaves++; }

static const rdp_images_ops ops = { pixels, make, drop, enter, leave };
static rdp_images s;

static bool set(uint32_t width, uint32_t address)
{
   return rdp_images_set(&s, G_IM_FMT_RGBA, G_IM_SIZ_16b, width, address, 320, 0);
}

static rdp_image *draw(float bottom)
{
   return rdp_images_begin(&s, bottom, 2.0f, 2.0f, RDRAM);
}

/* a tile at @tmem of what @width by @rows texels loaded from @address are of */
static rdp_image *loaded(uint32_t tmem, uint32_t address, uint32_t width, uint32_t rows, uint32_t *left, uint32_t *top)
{
   rdp_images_load(&s, tmem, ((width + 3) >> 2) * rows, address, 128 * 2, G_IM_SIZ_16b, rdram);
   return rdp_images_find(&s, tmem, (width + 3) >> 2, G_IM_FMT_RGBA, G_IM_SIZ_16b, left, top);
}

int main(void)
{
   const uint32_t at = 0x20000;
   uint32_t left = 0, top = 0;
   rdp_image *a;
   unsigned i;

   s.ops = &ops;
   rdp_images_start_list(&s);

   /* the first color image is no wider one's beside; the picture's never is */
   CHECK(!set(128, at));
   CHECK(!set(320, 0) && !draw(240.0f));
   CHECK(!s.colorless);
   CHECK(!rdp_images_set(&s, G_IM_FMT_I, G_IM_SIZ_8b, 64, at, 320, 0) && s.colorless);
   CHECK(!rdp_images_set(&s, G_IM_FMT_CI, G_IM_SIZ_16b, 64, at, 320, 0) && !s.colorless);

   /* one of 8 bits is where a picture is: shown now, or before the last
    * ones; an interlaced one a line on. The next one in RDRAM is not. */
   CHECK(!rdp_images_set(&s, G_IM_FMT_CI, G_IM_SIZ_8b, 640, at, 320, at + 640) && !s.colorless);
   for (i = 1; i < 8; i++)
      CHECK(!rdp_images_set(&s, G_IM_FMT_CI, G_IM_SIZ_8b, 640, at, 320, at + 0x10000 * i) && !s.colorless);
   CHECK(!rdp_images_set(&s, G_IM_FMT_CI, G_IM_SIZ_8b, 640, at - 0x1000, 320, at + 0x10000 * 7) && s.colorless);
   CHECK(!rdp_images_set(&s, G_IM_FMT_CI, G_IM_SIZ_8b, 640, at + 0x1000, 320, at + 0x10000 * 7) && s.colorless);
   CHECK(!rdp_images_set(&s, G_IM_FMT_CI, G_IM_SIZ_8b, 640, at, 320, at + 0x10000 * 3) && !s.colorless);
   CHECK(!rdp_images_set(&s, G_IM_FMT_CI, G_IM_SIZ_8b, 640, at, 320, at + 0x10000 * 9) && s.colorless);
   CHECK(!live && !enters);

   /* one is made where it is drawn to, and cleared; nothing is of it yet */
   CHECK(set(128, at) && !live);
   a = draw(47.5f);
   CHECK(a && a->width == 128 && a->height == 48 && a->w == 256 && a->h == 96 && live == 1 && enters == 1 && clears == 1);
   CHECK(draw(48.0f) == a && enters == 1);
   CHECK(!loaded(0, at, 32, 8, &left, &top));
   CHECK(!set(320, 0) && leaves == 1);

   /* a part of it, by where it is loaded from */
   CHECK(loaded(16, at + 2 * (128 * 12 + 40), 32, 8, &left, &top) == a && left == 40 && top == 12);
   CHECK(!rdp_images_find(&s, 16, 8, G_IM_FMT_IA, G_IM_SIZ_16b, &left, &top));
   CHECK(!rdp_images_find(&s, 16, 8, G_IM_FMT_RGBA, G_IM_SIZ_32b, &left, &top));
   CHECK(!rdp_images_find(&s, 0, 8, G_IM_FMT_RGBA, G_IM_SIZ_16b, &left, &top));
   /* loaded over, by anything */
   rdp_images_load(&s, 8, 9, 0x40000, 64, G_IM_SIZ_16b, rdram);
   CHECK(!rdp_images_find(&s, 16, 8, G_IM_FMT_RGBA, G_IM_SIZ_16b, &left, &top));
   /* lines of another length are none of its */
   rdp_images_load(&s, 0, 64, at, 100, G_IM_SIZ_16b, rdram);
   CHECK(!rdp_images_find(&s, 0, 8, G_IM_FMT_RGBA, G_IM_SIZ_16b, &left, &top));
   /* a block, by the tile's lines */
   rdp_images_load(&s, 0, 256, at + 256 * 4, RDP_IMAGE_BLOCK, G_IM_SIZ_16b, rdram);
   CHECK(rdp_images_find(&s, 0, 32, G_IM_FMT_RGBA, G_IM_SIZ_16b, &left, &top) == a && left == 0 && top == 4);
   CHECK(!rdp_images_find(&s, 0, 16, G_IM_FMT_RGBA, G_IM_SIZ_16b, &left, &top));

   /* drawn to again: as it was, what was loaded no more */
   CHECK(set(128, at) && draw(48.0f) == a && clears == 1);
   CHECK(!rdp_images_find(&s, 0, 32, G_IM_FMT_RGBA, G_IM_SIZ_16b, &left, &top));
   rdp_images_end_list(&s, rdram);

   /* the next list has it, until the CPU writes there */
   rdp_images_start_list(&s);
   CHECK(!set(320, 0) && loaded(0, at, 32, 8, &left, &top) == a);
   rdp_images_end_list(&s, rdram);
   memory[(at + 0x1000) / 4] = 1;
   rdp_images_start_list(&s);
   CHECK(!loaded(0, at, 32, 8, &left, &top));
   clears = 0;
   CHECK(set(128, at) && draw(48.0f) && clears == 1);
   CHECK(!set(320, 0) && loaded(0, at, 32, 8, &left, &top));

   /* another in its place, of another size, and the picture over both */
   CHECK(set(100, at) && draw(48.0f) && live == 2);
   CHECK(!set(320, 0) && !loaded(0, at, 32, 8, &left, &top));
   rdp_images_load(&s, 0, 64, at, 200, G_IM_SIZ_16b, rdram);
   CHECK(rdp_images_find(&s, 0, 8, G_IM_FMT_RGBA, G_IM_SIZ_16b, &left, &top));
   CHECK(!set(320, at - 0x8000) && !draw(20.0f));
   rdp_images_load(&s, 0, 64, at, 200, G_IM_SIZ_16b, rdram);
   CHECK(rdp_images_find(&s, 0, 8, G_IM_FMT_RGBA, G_IM_SIZ_16b, &left, &top));
   CHECK(!draw(240.0f) && !rdp_images_find(&s, 0, 8, G_IM_FMT_RGBA, G_IM_SIZ_16b, &left, &top));

   /* another scale is another texture; one past RDRAM's end is none */
   CHECK(set(128, at) && rdp_images_begin(&s, 48.0f, 3.0f, 3.0f, RDRAM)->w == 384);
   CHECK(set(128, RDRAM - 256) && !draw(48.0f));

   /* no more than are kept, and none left at the end */
   for (i = 0; i < 2 * RDP_IMAGES; i++)
      CHECK(set(64, 0x40000 + 0x2000 * i) && draw(32.0f));
   CHECK(live == RDP_IMAGES);
   for (i = 0; i < 2 * RDP_IMAGE_LOADS; i++)
      rdp_images_load(&s, 32 * i, 32, 0x40000 + 0x2000 * (2 * RDP_IMAGES - 2), 128, G_IM_SIZ_16b, rdram);
   CHECK(s.loads == RDP_IMAGE_LOADS);
   rdp_images_destroy(&s);
   CHECK(!live && !s.current && s.ops == &ops);

   if (failures)
   {
      printf("%d failure(s)\n", failures);
      return 1;
   }
   printf("test_rdp_images: ok\n");
   return 0;
}
