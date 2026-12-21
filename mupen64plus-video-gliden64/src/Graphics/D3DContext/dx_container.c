/* The DXBC/DXIL container digest: MD5's rounds with its own padding, as
 * the D3D runtimes check it (published in DirectXShaderCompiler,
 * lib/DxilHash). C89. */

#include <stdlib.h>
#include <string.h>

#include "dx_shader.h"

#define DX_ROTL(x, s) (((x) << (s)) | ((x) >> (32 - (s))))
#define DX_FF(a, b, c, d, x, s, ac) { a += ((b & c) | (~b & d)) + x + ac; a = DX_ROTL(a, s) + b; }
#define DX_GG(a, b, c, d, x, s, ac) { a += ((b & d) | (c & ~d)) + x + ac; a = DX_ROTL(a, s) + b; }
#define DX_HH(a, b, c, d, x, s, ac) { a += (b ^ c ^ d) + x + ac;          a = DX_ROTL(a, s) + b; }
#define DX_II(a, b, c, d, x, s, ac) { a += (c ^ (b | ~d)) + x + ac;       a = DX_ROTL(a, s) + b; }

static uint32_t dx_le32(const uint8_t *p)
{
   return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void dx_md5_block(uint32_t *state, const uint8_t *block)
{
   uint32_t x[16];
   uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
   unsigned i;
   for (i = 0; i < 16; i++)
      x[i] = dx_le32(block + 4 * i);

   DX_FF(a, b, c, d, x[0], 7, 0xd76aa478u);  DX_FF(d, a, b, c, x[1], 12, 0xe8c7b756u);
   DX_FF(c, d, a, b, x[2], 17, 0x242070dbu); DX_FF(b, c, d, a, x[3], 22, 0xc1bdceeeu);
   DX_FF(a, b, c, d, x[4], 7, 0xf57c0fafu);  DX_FF(d, a, b, c, x[5], 12, 0x4787c62au);
   DX_FF(c, d, a, b, x[6], 17, 0xa8304613u); DX_FF(b, c, d, a, x[7], 22, 0xfd469501u);
   DX_FF(a, b, c, d, x[8], 7, 0x698098d8u);  DX_FF(d, a, b, c, x[9], 12, 0x8b44f7afu);
   DX_FF(c, d, a, b, x[10], 17, 0xffff5bb1u); DX_FF(b, c, d, a, x[11], 22, 0x895cd7beu);
   DX_FF(a, b, c, d, x[12], 7, 0x6b901122u); DX_FF(d, a, b, c, x[13], 12, 0xfd987193u);
   DX_FF(c, d, a, b, x[14], 17, 0xa679438eu); DX_FF(b, c, d, a, x[15], 22, 0x49b40821u);

   DX_GG(a, b, c, d, x[1], 5, 0xf61e2562u);  DX_GG(d, a, b, c, x[6], 9, 0xc040b340u);
   DX_GG(c, d, a, b, x[11], 14, 0x265e5a51u); DX_GG(b, c, d, a, x[0], 20, 0xe9b6c7aau);
   DX_GG(a, b, c, d, x[5], 5, 0xd62f105du);  DX_GG(d, a, b, c, x[10], 9, 0x02441453u);
   DX_GG(c, d, a, b, x[15], 14, 0xd8a1e681u); DX_GG(b, c, d, a, x[4], 20, 0xe7d3fbc8u);
   DX_GG(a, b, c, d, x[9], 5, 0x21e1cde6u);  DX_GG(d, a, b, c, x[14], 9, 0xc33707d6u);
   DX_GG(c, d, a, b, x[3], 14, 0xf4d50d87u); DX_GG(b, c, d, a, x[8], 20, 0x455a14edu);
   DX_GG(a, b, c, d, x[13], 5, 0xa9e3e905u); DX_GG(d, a, b, c, x[2], 9, 0xfcefa3f8u);
   DX_GG(c, d, a, b, x[7], 14, 0x676f02d9u); DX_GG(b, c, d, a, x[12], 20, 0x8d2a4c8au);

   DX_HH(a, b, c, d, x[5], 4, 0xfffa3942u);  DX_HH(d, a, b, c, x[8], 11, 0x8771f681u);
   DX_HH(c, d, a, b, x[11], 16, 0x6d9d6122u); DX_HH(b, c, d, a, x[14], 23, 0xfde5380cu);
   DX_HH(a, b, c, d, x[1], 4, 0xa4beea44u);  DX_HH(d, a, b, c, x[4], 11, 0x4bdecfa9u);
   DX_HH(c, d, a, b, x[7], 16, 0xf6bb4b60u); DX_HH(b, c, d, a, x[10], 23, 0xbebfbc70u);
   DX_HH(a, b, c, d, x[13], 4, 0x289b7ec6u); DX_HH(d, a, b, c, x[0], 11, 0xeaa127fau);
   DX_HH(c, d, a, b, x[3], 16, 0xd4ef3085u); DX_HH(b, c, d, a, x[6], 23, 0x04881d05u);
   DX_HH(a, b, c, d, x[9], 4, 0xd9d4d039u);  DX_HH(d, a, b, c, x[12], 11, 0xe6db99e5u);
   DX_HH(c, d, a, b, x[15], 16, 0x1fa27cf8u); DX_HH(b, c, d, a, x[2], 23, 0xc4ac5665u);

   DX_II(a, b, c, d, x[0], 6, 0xf4292244u);  DX_II(d, a, b, c, x[7], 10, 0x432aff97u);
   DX_II(c, d, a, b, x[14], 15, 0xab9423a7u); DX_II(b, c, d, a, x[5], 21, 0xfc93a039u);
   DX_II(a, b, c, d, x[12], 6, 0x655b59c3u); DX_II(d, a, b, c, x[3], 10, 0x8f0ccc92u);
   DX_II(c, d, a, b, x[10], 15, 0xffeff47du); DX_II(b, c, d, a, x[1], 21, 0x85845dd1u);
   DX_II(a, b, c, d, x[8], 6, 0x6fa87e4fu);  DX_II(d, a, b, c, x[15], 10, 0xfe2ce6e0u);
   DX_II(c, d, a, b, x[6], 15, 0xa3014314u); DX_II(b, c, d, a, x[13], 21, 0x4e0811a1u);
   DX_II(a, b, c, d, x[4], 6, 0xf7537e82u);  DX_II(d, a, b, c, x[11], 10, 0xbd3af235u);
   DX_II(c, d, a, b, x[2], 15, 0x2ad7d2bbu); DX_II(b, c, d, a, x[9], 21, 0xeb86d391u);

   state[0] += a;
   state[1] += b;
   state[2] += c;
   state[3] += d;
}

static void dx_put32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)v;
   p[1] = (uint8_t)(v >> 8);
   p[2] = (uint8_t)(v >> 16);
   p[3] = (uint8_t)(v >> 24);
}

/* Unlike MD5 the length goes in front of the last block's bytes, in bits,
 * and its last word holds (length << 1) | 1. */
void dx_container_digest(uint8_t *container, size_t size)
{
   static const uint8_t pad[64] = { 0x80 };
   const uint8_t *data  = container + 20;
   uint32_t       count = (uint32_t)(size - 20);
   uint32_t       left  = count & 63u;
   uint32_t       state[4];
   uint8_t        block[64];
   size_t         off;
   uint32_t       full = count - left;

   state[0] = 0x67452301u;
   state[1] = 0xefcdab89u;
   state[2] = 0x98badcfeu;
   state[3] = 0x10325476u;

   for (off = 0; off < full; off += 64)
      dx_md5_block(state, data + off);

   if (left < 56)
   {
      dx_put32(block, count << 3);
      memcpy(block + 4, data + full, left);
      memcpy(block + 4 + left, pad, 56 - left);
      dx_put32(block + 60, 1u | (count << 1));
      dx_md5_block(state, block);
   }
   else
   {
      memcpy(block, data + full, left);
      memcpy(block + left, pad, 64 - left);
      dx_md5_block(state, block);
      dx_put32(block, count << 3);
      memset(block + 4, 0, 56);
      dx_put32(block + 60, 1u | (count << 1));
      dx_md5_block(state, block);
   }

   dx_put32(container + 4, state[0]);
   dx_put32(container + 8, state[1]);
   dx_put32(container + 12, state[2]);
   dx_put32(container + 16, state[3]);
}

int dx_blob_reserve(dx_blob *b, size_t bytes)
{
   uint8_t *d;
   size_t   cap;
   if (b->cap >= bytes)
      return 0;
   cap = bytes + bytes / 2 + 256;
   d   = (uint8_t*)realloc(b->data, cap);
   if (!d)
      return -1;
   b->data = d;
   b->cap  = cap;
   return 0;
}

void dx_blob_free(dx_blob *b)
{
   free(b->data);
   b->data = NULL;
   b->size = b->cap = 0;
}
