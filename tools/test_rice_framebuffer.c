/* Rice's texels copied into the N64's colour image in RDRAM
 * (mupen64plus-video-rice/src/FrameBufferRDRAM.c):
 *
 *   * 16 bits: the tile's texture, A8R8G8B8, as RGBA 5551 at the colour
 *     image's address (within RDRAM's size), its width a row, from (x0, y0);
 *     the texture read, nothing put on the GPU again;
 *   * RGBA 5551 of A8R8G8B8: each channel's top five bits, alpha its top. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FrameBuffer.h"
#include "RenderBase.h"
#include "TextureManager.h"
#include "Video.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

/* ---- what Rice gives them ---- */
static uint8_t ram[0x10000];
RenderTexture g_textures[MAX_TEXTURES];
GFX_INFO gfx_info;
uint32_t g_dwRamSize = sizeof(ram);
SetImgInfo g_CI;

/* ---- a texture of its own, counting its uploads ---- */
static int uploads;
static void count_upload(CTexture *tex) { (void)tex; uploads++; }
static void count_release(CTexture *tex) { (void)tex; }
static const CTextureOps counting = { count_upload, count_release };
static uint32_t pixels[8 * 4];

static uint16_t at16(uint32_t addr) { return *(uint16_t *)&ram[addr]; }

static void sixteen(void)
{
   CTexture tex;
   int i;

   CHECK(ConvertRGBATo555(0xFFFF0000) == 0xF801);
   CHECK(ConvertRGBATo555(0x0000FF00) == 0x07C0);
   CHECK(ConvertRGBATo555(0x000000FF) == 0x003E);
   CHECK(ConvertRGBATo555(0x80000000) == 0x0001);
   CHECK(ConvertRGBATo555(0x7F070707) == 0x0000);
   CHECK(ConvertRGBATo555(0x00081018) == 0x0886);   /* 1, 2, 3 of 31 */

   CTexture_Init(&tex, &counting, 3, 2, AS_NORMAL);
   tex.m_dwCreatedTextureWidth = 8;
   tex.m_dwCreatedTextureHeight = 4;
   tex.m_pTexture = pixels;
   for (i = 0; i < 8 * 4; i++)
      pixels[i] = 0x80000000u | (uint32_t)(i << 3) << 16;   /* red i, opaque */
   g_textures[2].m_pCTexture = &tex;

   memset(ram, 0xEE, sizeof(ram));
   g_CI.dwAddr = 0x1000;
   g_CI.dwWidth = 16;
   uploads = 0;
   TexRectToN64FrameBuffer_16b(5, 2, 3, 2, 2);
   CHECK(uploads == 0);
   /* row y + 2, 16 wide, from x 5: the texture's row y, its pitch 8 */
   CHECK(at16(0x1000 + (2 * 16 + 5) * 2) == ConvertRGBATo555(pixels[0]));
   CHECK(at16(0x1000 + (2 * 16 + 7) * 2) == ConvertRGBATo555(pixels[2]));
   CHECK(at16(0x1000 + (3 * 16 + 6) * 2) == ConvertRGBATo555(pixels[8 + 1]));
   CHECK(at16(0x1000 + (3 * 16 + 7) * 2) == ((9 + 1) << 11 | 1));
   /* nothing else */
   CHECK(at16(0x1000 + (2 * 16 + 4) * 2) == 0xEEEE && at16(0x1000 + (2 * 16 + 8) * 2) == 0xEEEE);
   CHECK(at16(0x1000 + (1 * 16 + 5) * 2) == 0xEEEE && at16(0x1000 + (4 * 16 + 5) * 2) == 0xEEEE);
   /* the address within RDRAM's size */
   memset(ram, 0xEE, sizeof(ram));
   g_CI.dwAddr = 0x1000 + sizeof(ram);
   TexRectToN64FrameBuffer_16b(0, 0, 1, 1, 2);
   CHECK(at16(0x1000) == ConvertRGBATo555(pixels[0]));
   /* no pixels: nothing */
   memset(ram, 0xEE, sizeof(ram));
   tex.m_pTexture = NULL;
   TexRectToN64FrameBuffer_16b(0, 0, 1, 1, 2);
   CHECK(at16(0x1000) == 0xEEEE && uploads == 0);
}

int main(void)
{
   gfx_info.RDRAM = ram;
   sixteen();
   printf("rice frame buffer: %s\n", failures ? "FAILED" : "ok");
   return failures ? 1 : 0;
}
