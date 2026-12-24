/* test_gliden64_tximage -- GLideNHQ's hi-res texture files, read and written.
 *
 * TxImage (PNG through rpng, uncompressed Windows BMP by hand) went from a
 * C++ class to C89 functions. This writes a PNG with padded rows and reads
 * it back texel for texel; builds BMPs of 4, 8, 24 and 32 bits a pixel
 * and holds what is read to what GLideNHQ has always made of them (rows
 * turned top-down, 4-bit indices stuffed into bytes, the width the padded
 * row's, 24 bits copied into RGBA with a full alpha); and holds files it
 * cannot take (compressed, top-down, short, not a BMP, none there) to
 * nothing read.
 *
 *   ./test_gliden64_tximage [dir, /tmp by default: its files are removed after]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <encodings/crc32.h>

#include "GLideNHQ/TxImage.h"

static int failures;
static char dir[512] = "/tmp";

static void check(int ok, const char *what)
{
   if (!ok)
   {
      printf("FAIL: %s\n", what);
      failures++;
   }
}

static const char *at(const char *name)
{
   static char path[600];
   sprintf(path, "%s/%s", dir, name);
   return path;
}

static void put32(unsigned char *p, unsigned v)
{
   p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
   p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}

/* a BMP: the two headers and @rows rows of @row_bytes, bottom row first */
static size_t bmp(unsigned char *f, int width, int height, int bits, unsigned compression,
      const unsigned char *rows, size_t row_bytes, unsigned nrows)
{
   const size_t off = 14 + 40 + (bits <= 8 ? (size_t)(4u << bits) : 0);
   memset(f, 0, off);
   f[0] = 'B'; f[1] = 'M';
   put32(f + 2, (unsigned)(off + row_bytes * nrows));
   put32(f + 10, (unsigned)off);
   put32(f + 14, 40);
   put32(f + 18, (unsigned)width);
   put32(f + 22, (unsigned)height);
   f[26] = 1;
   f[28] = (unsigned char)bits;
   put32(f + 30, compression);
   memcpy(f + off, rows, row_bytes * nrows);
   return off + row_bytes * nrows;
}

static void save(const char *name, const unsigned char *b, size_t n)
{
   FILE *f = fopen(at(name), "wb");
   if (f)
   {
      fwrite(b, 1, n, f);
      fclose(f);
   }
}

static uint8 *read_bmp(const char *name, int *w, int *h, int *fmt)
{
   *w = *h = -1;
   *fmt = -1;
   return tximage_read_bmp(at(name), w, h, fmt);
}

static void none_read(const char *name, const char *what)
{
   int w, h, fmt;
   uint8 *img = read_bmp(name, &w, &h, &fmt);
   check(!img && w == 0 && h == 0 && fmt == TXI_NONE, what);
   free(img);
}

/* A PNG that names a colour space holds the same texels as one that names
 * none: linear light by its gAMA, with chromaticities that are not sRGB's */
static void tagged_png(void)
{
   static const unsigned chrm[8] = { 31270, 32900, 64000, 33000, 30000, 60000, 15000, 6000 };
   unsigned char texels[16 * 16 * 4], f[4096], tags[16 + 44];
   uint8 *read;
   FILE *fp;
   size_t n;
   unsigned i;
   int w, h, fmt;

   for (i = 0; i < sizeof(texels); i++)
      texels[i] = (unsigned char)(i * 37 + (i >> 5));
   check(tximage_write_png(texels, at("txtag.png"), 16, 16, 64) != 0, "a png to tag written");
   fp = fopen(at("txtag.png"), "rb");
   n  = fp ? fread(f, 1, sizeof(f), fp) : 0;
   if (fp)
      fclose(fp);
   check(n > 33 && n < sizeof(f), "the png to tag read");
   if (n <= 33 || n >= sizeof(f))
      return;

   memset(tags, 0, sizeof(tags));
   tags[3] = 4;
   memcpy(tags + 4, "gAMA", 4);
   tags[9] = 0x01; tags[10] = 0x86; tags[11] = 0xa0; /* 100000 */
   tags[19] = 32;
   memcpy(tags + 20, "cHRM", 4);
   for (i = 0; i < 8; i++)
   {
      tags[24 + i * 4 + 1] = (unsigned char)(chrm[i] >> 16);
      tags[24 + i * 4 + 2] = (unsigned char)(chrm[i] >> 8);
      tags[24 + i * 4 + 3] = (unsigned char)chrm[i];
   }
   {
      const unsigned a = encoding_crc32(0, tags + 4, 8), b = encoding_crc32(0, tags + 20, 36);
      for (i = 0; i < 4; i++)
      {
         tags[12 + i] = (unsigned char)(a >> (24 - i * 8));
         tags[56 + i] = (unsigned char)(b >> (24 - i * 8));
      }
   }

   /* after the signature and IHDR */
   fp = fopen(at("txtag.png"), "wb");
   if (!fp)
      return;
   fwrite(f, 1, 33, fp);
   fwrite(tags, 1, sizeof(tags), fp);
   fwrite(f + 33, 1, n - 33, fp);
   fclose(fp);
   read = tximage_read_png(at("txtag.png"), &w, &h, &fmt);
   check(read && w == 16 && h == 16 && !memcmp(read, texels, sizeof(texels)),
         "a png's texels are as stored, whatever colour space it names");
   free(read);
   remove(at("txtag.png"));
}

/* RGB with a transparent colour: 4 x 1, the first and last texel that colour */
static void keyed_png(void)
{
   static const unsigned char png[] = {
      0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
      0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01,
      0x08, 0x02, 0x00, 0x00, 0x00, 0x76, 0x5e, 0x98, 0x9a, 0x00, 0x00, 0x00,
      0x06, 0x74, 0x52, 0x4e, 0x53, 0x00, 0x0a, 0x00, 0x14, 0x00, 0x1e, 0xc5,
      0x36, 0x29, 0xff, 0x00, 0x00, 0x00, 0x12, 0x49, 0x44, 0x41, 0x54, 0x78,
      0x9c, 0x63, 0xe0, 0x12, 0x91, 0xe3, 0x12, 0x91, 0x3f, 0x01, 0x22, 0xe5,
      0x00, 0x0a, 0x50, 0x01, 0xb0, 0x6c, 0x48, 0x58, 0xdc, 0x00, 0x00, 0x00,
      0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82 };
   static const unsigned char want[16] = {
      10, 20, 30, 0, 10, 20, 31, 255, 200, 20, 30, 255, 10, 20, 30, 0 };
   int w, h, fmt;
   uint8 *read;

   save("txkey.png", png, sizeof(png));
   read = tximage_read_png(at("txkey.png"), &w, &h, &fmt);
   check(read && w == 4 && h == 1 && !memcmp(read, want, sizeof(want)),
         "a png's transparent colour has no alpha");
   free(read);
   remove(at("txkey.png"));
}

int main(int argc, char **argv)
{
   static unsigned char file[1 << 16];
   int w, h, fmt;
   uint8 *img;
   unsigned i;

   if (argc > 1)
      sprintf(dir, "%s", argv[1]);

   /* PNG: 7 x 5 RGBA8 rows 36 bytes apart, back as 7 x 5 */
   {
      unsigned char src[36 * 5];
      int ok = 1, x, y;
      for (i = 0; i < sizeof(src); i++)
         src[i] = (unsigned char)(i * 37 + (i >> 3));
      check(tximage_write_png(src, at("tximage.png"), 7, 5, 36) != 0, "a PNG written");
      img = tximage_read_png(at("tximage.png"), &w, &h, &fmt);
      check(img && w == 7 && h == 5 && fmt == TXI_RGBA8, "the PNG read back as 7 x 5 RGBA8");
      if (img)
         for (y = 0; y < 5; y++)
            for (x = 0; x < 7 * 4; x++)
               ok &= img[y * 28 + x] == src[y * 36 + x];
      check(img && ok, "the PNG's texels as written");
      free(img);
      img = tximage_read_png(at("tximage-none.png"), &w, &h, &fmt);
      check(!img && w == 0 && h == 0 && fmt == TXI_NONE, "no PNG there, nothing read");
   }

   tagged_png();
   keyed_png();

   /* 24 bits, 3 x 2: rows of 9 bytes padded to 12, bottom first */
   {
      unsigned char rows[24];
      static const unsigned char want[24] = {
         21, 22, 23, 255, 24, 25, 26, 255, 27, 28, 29, 255,
         1, 2, 3, 255, 4, 5, 6, 255, 7, 8, 9, 255 };
      memset(rows, 0xee, sizeof(rows));
      for (i = 0; i < 9; i++)
      {
         rows[i] = (unsigned char)(1 + i);
         rows[12 + i] = (unsigned char)(21 + i);
      }
      save("tximage24.bmp", file, bmp(file, 3, 2, 24, 0, rows, 12, 2));
      img = read_bmp("tximage24.bmp", &w, &h, &fmt);
      check(img && w == 3 && h == 2 && fmt == TXI_RGBA8 && !memcmp(img, want, 24),
            "24 bits: top row first, the bytes as they are, alpha full");
      free(img);
   }

   /* 32 bits, 2 x 2: the rows copied, top first */
   {
      unsigned char rows[16];
      for (i = 0; i < 16; i++)
         rows[i] = (unsigned char)(100 + i);
      save("tximage32.bmp", file, bmp(file, 2, 2, 32, 0, rows, 8, 2));
      img = read_bmp("tximage32.bmp", &w, &h, &fmt);
      check(img && w == 2 && h == 2 && fmt == TXI_RGBA8 && !memcmp(img, rows + 8, 8) && !memcmp(img + 8, rows, 8),
            "32 bits: the rows turned");
      free(img);
   }

   /* 8 bits, 5 x 2: rows padded to 8, the width read is the row's */
   {
      unsigned char rows[16];
      for (i = 0; i < 16; i++)
         rows[i] = (unsigned char)(i * 3);
      save("tximage8.bmp", file, bmp(file, 5, 2, 8, 0, rows, 8, 2));
      img = read_bmp("tximage8.bmp", &w, &h, &fmt);
      check(img && w == 8 && h == 2 && fmt == TXI_COLOR_INDEX8 && !memcmp(img, rows + 8, 8) && !memcmp(img + 8, rows, 8),
            "8 bits: indices, the rows turned, as wide as the padded row");
      free(img);
   }

   /* 4 bits, 3 x 2: a 4-byte row, each byte two indices, low nibble first */
   {
      static const unsigned char rows[8] = { 0x21, 0x43, 0x65, 0x87, 0xa9, 0xcb, 0xed, 0x0f };
      static const unsigned char want[16] = {
         9, 10, 11, 12, 13, 14, 15, 0, 1, 2, 3, 4, 5, 6, 7, 8 };
      save("tximage4.bmp", file, bmp(file, 3, 2, 4, 0, rows, 4, 2));
      img = read_bmp("tximage4.bmp", &w, &h, &fmt);
      check(img && w == 8 && h == 2 && fmt == TXI_COLOR_INDEX8 && !memcmp(img, want, 16),
            "4 bits: each nibble a byte, low first, the rows turned");
      free(img);
   }

   /* files it does not take */
   {
      unsigned char rows[24];
      size_t n;
      memset(rows, 1, sizeof(rows));
      save("tximage-rle.bmp", file, bmp(file, 3, 2, 24, 1, rows, 12, 2));
      none_read("tximage-rle.bmp", "a compressed BMP not read");
      n = bmp(file, 3, 2, 24, 0, rows, 12, 2);
      put32(file + 22, (unsigned)-2);
      save("tximage-topdown.bmp", file, n);
      none_read("tximage-topdown.bmp", "a top-down BMP not read");
      n = bmp(file, 3, 2, 24, 0, rows, 12, 2);
      save("tximage-short.bmp", file, n - 1);
      none_read("tximage-short.bmp", "a BMP a byte short not read");
      n = bmp(file, 3, 2, 16, 0, rows, 8, 2);
      save("tximage16.bmp", file, n);
      none_read("tximage16.bmp", "a 16-bit BMP not read");
      n = bmp(file, 3, 2, 24, 0, rows, 12, 2);
      file[0] = 'X';
      save("tximage-notbm.bmp", file, n);
      none_read("tximage-notbm.bmp", "a file not a BMP not read");
      none_read("tximage-none.bmp", "no BMP there, nothing read");
   }

   {
      static const char *const made[] = { "tximage.png", "tximage24.bmp", "tximage32.bmp", "tximage8.bmp",
         "tximage4.bmp", "tximage-rle.bmp", "tximage-topdown.bmp", "tximage-short.bmp", "tximage16.bmp",
         "tximage-notbm.bmp" };
      for (i = 0; i < sizeof(made) / sizeof(made[0]); i++)
         remove(at(made[i]));
   }

   printf("test_gliden64_tximage: %s\n", failures ? "FAIL" : "ok");
   return failures != 0;
}
