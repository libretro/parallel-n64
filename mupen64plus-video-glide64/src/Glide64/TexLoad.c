
#include "TexLoad.h"
#include "Gfx_1.3.h"
#include "Combine.h"
#include "Util.h"
#include "GlideExtensions.h"

#include "../../Graphics/RDP/gDP_state.h"
#include "../../Graphics/RDP/rdp_yuv.h"
#include "../../Graphics/image_convert.h"

#define ALOWORD(x)   (*((uint16_t*)&x))   // low word

static INLINE void load4bCI(uint8_t *src, uint8_t *dst, int wid_64, int height, uint16_t line, int ext, uint16_t *palette)
{
    uint32_t *src32 =(uint32_t*)src;
    uint32_t *dst32 =(uint32_t*)dst;
    unsigned odd = 0;

    while (height--)
    {
        int width = wid_64;

        while (width--)
        {
            uint32_t v12 = m64p_swap32(src32[odd]);
            uint32_t v16 = m64p_swap32(src32[!odd]);
            uint32_t pix = width + 1;

            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((v12 >> 23) & 0x1E)), 1);
            pix = pix << 16;
            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((v12 >> 27) & 0x1E)), 1);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((v12 >> 15) & 0x1E)), 1);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((v12 >> 19) & 0x1E)), 1);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((v12 >> 7) & 0x1E)), 1);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((v12 >> 11) & 0x1E)), 1);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + (2 *(uint8_t)v12 & 0x1E)), 1);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((v12 >> 3) & 0x1E)), 1);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((v16 >> 23) & 0x1E)), 1);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((v16 >> 27) & 0x1E)), 1);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((v16 >> 15) & 0x1E)), 1);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((v16 >> 19) & 0x1E)), 1);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((v16 >> 7) & 0x1E)), 1);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((v16 >> 11) & 0x1E)), 1);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + (2 *(uint8_t)v16 & 0x1E)), 1);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((v16 >> 3) & 0x1E)), 1);
            *dst32++ = pix;

            src32 += 2;
        }

        src32 =(uint32_t*)&src[(line +(uintptr_t)src32 -(uintptr_t)src) & 0x7FF];
        dst32 =(uint32_t*)((uint8_t*)dst32 + ext);

        odd ^= 1;
    }
}

static INLINE void load4bIAPal(uint8_t *src, uint8_t *dst, int wid_64, int height, int line, int ext, uint16_t *palette)
{
    uint32_t *src32 =(uint32_t*)src;
    uint32_t *dst32 =(uint32_t*)dst;
    unsigned odd = 0;

    while (height--)
    {
        int width = wid_64;
        while (width--)
        {
            uint32_t ab = m64p_swap32(src32[odd]);
            uint32_t cd = m64p_swap32(src32[!odd]);
            uint32_t pix = width + 1;

            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + ((ab >> 23) & 0x1E)), 8);
            pix = pix << 16;
            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + ((ab >> 27) & 0x1E)), 8);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + ((ab >> 15) & 0x1E)), 8);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + ((ab >> 19) & 0x1E)), 8);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + ((ab >> 7) & 0x1E)), 8);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + ((ab >> 11) & 0x1E)), 8);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + (2 *(uint8_t)ab & 0x1E)), 8);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + ((ab >> 3) & 0x1E)), 8);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + ((cd >> 23) & 0x1E)), 8);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + ((cd >> 27) & 0x1E)), 8);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + ((cd >> 15) & 0x1E)), 8);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + ((cd >> 19) & 0x1E)), 8);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + ((cd >> 7) & 0x1E)), 8);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + ((cd >> 11) & 0x1E)), 8);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + (2 *(uint8_t)cd & 0x1E)), 8);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t *)((char *)palette + ((cd >> 3) & 0x1E)), 8);
            *dst32++ = pix;

            src32 += 2;
        }

        src32 =(uint32_t*)&src[(line +(uintptr_t)src32 -(uintptr_t)src) & 0x7FF];
        dst32 =(uint32_t*)((uint8_t*)dst32 + ext);

        odd ^= 1;
    }
}

/* IA 3+1 as alpha-intensity 8+8: the three bits of intensity repeated
 * to eight, as the RDP makes them, the alpha bit 0 or 255. Four bits a
 * channel (alpha-intensity 4+4) cannot hold the intensity evenly. */
static INLINE void load4bIA(uint8_t *src, uint8_t *dst, int wid_64, int height, int line, int ext)
{
   unsigned odd = 0;
   const uint32_t *src32 = (const uint32_t*)src;
   uint16_t *dst16       = (uint16_t*)dst;

   while (height--)
   {
      int count = wid_64;
      while (count--)
      {
         int half, k;
         for (half = 0; half < 2; half++)
         {
            const uint32_t w = m64p_swap32(src32[half ? !odd : odd]);
            for (k = 28; k >= 0; k -= 4)
            {
               const uint32_t n = (w >> k) & 0xF;
               const uint32_t i = n >> 1;
               *dst16++ = (uint16_t)(((n & 1) ? 0xFF00u : 0u) | (i << 5) | (i << 2) | (i >> 1));
            }
         }
         src32 += 2;
      }

      src32 = (const uint32_t*)((const char*)src32 + line);
      dst16 = (uint16_t*)((char*)dst16 + ext);
      odd ^= 1;
   }
}

static INLINE void load4bI(uint8_t *src, uint8_t *dst, int wid_64, int height, int line, int ext)
{
    uint32_t *src32 =(uint32_t*)src;
    uint32_t *dst32 =(uint32_t*)dst;
    unsigned odd = 0;

    while (height--)
    {
        int width = wid_64;

        while (width--)
        {
            uint32_t ab = m64p_swap32(src32[odd]);
            uint32_t cd = m64p_swap32(src32[!odd]);
            uint32_t pix;

            pix = ab >> 4;
            *dst32++ = (16 * ((ab << 8) & 0xF000000)) | ((ab << 8) & 0xF000000) | (16 * (pix & 0xF0000)) | (pix & 0xF0000) | (16 * ((ab >> 16) & 0xF00)) | ((ab >> 16) & 0xF00) | (16 * (ab >> 28)) | (ab >> 28);

            pix = ab << 12;
            *dst32++ = (16 * ((ab << 24) & 0xF000000)) | ((ab << 24) & 0xF000000) | (16 * (pix & 0xF0000)) | (pix & 0xF0000) | (16 * (ab & 0xF00)) | (ab & 0xF00) | (16 * ((uint16_t)ab >> 12)) | ((uint16_t)ab >> 12);

            pix = cd >> 4;
            *dst32++ = (16 * ((cd << 8) & 0xF000000)) | ((cd << 8) & 0xF000000) | (16 * (pix & 0xF0000)) | (pix & 0xF0000) | (16 * ((cd >> 16) & 0xF00)) | ((cd >> 16) & 0xF00) | (16 * (cd >> 28)) | (cd >> 28);

            pix = cd << 12;
            *dst32++ = (16 * ((cd << 24) & 0xF000000)) | ((cd << 24) & 0xF000000) | (16 * (pix & 0xF0000)) | (pix & 0xF0000) | (16 * (cd & 0xF00)) | (cd & 0xF00) | (16 * ((uint16_t)cd >> 12)) | ((uint16_t)cd >> 12);

            src32 += 2;
        }

        src32 =(uint32_t*)((uint8_t*)src32 + line);
        dst32 =(uint32_t*)((uint8_t*)dst32 + ext);
        odd ^= 1;
    }
}

static INLINE void load8bCI(uint8_t *src, uint8_t *dst, int wid_64, int height, int line, int ext, uint16_t *palette)
{
    uint32_t *src32 =(uint32_t*)src;
    uint32_t *dst32 =(uint32_t *)dst;
    unsigned odd = 0;

    while (height--)
    {
        int width = wid_64;

        while (width--)
        {
            uint32_t abcd = m64p_swap32(src32[odd]);
            uint32_t efgh = m64p_swap32(src32[!odd]);
            uint32_t pix = width + 1;

            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((abcd >> 15) & 0x1FE)), 1);
            pix = pix << 16;
            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((abcd >> 23) & 0x1FE)), 1);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + (2 *(uint16_t)abcd & 0x1FE)), 1);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((abcd >> 7) & 0x1FE)), 1);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((efgh >> 15) & 0x1FE)), 1);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((efgh >> 23) & 0x1FE)), 1);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + (2 *(uint16_t)efgh & 0x1FE)), 1);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t*)((uint8_t*)palette + ((efgh >> 7) & 0x1FE)), 1);
            *dst32++ = pix;

            src32 += 2;
        }

        src32 =(uint32_t*)&src[(line +(uintptr_t)src32 -(uintptr_t)src) & 0x7FF];
        dst32 =(uint32_t*)((char *)dst32 + ext);

        odd ^= 1;
    }
}

static INLINE void load8bIA8(uint8_t *src, uint8_t *dst, int wid_64, int height, int line, int ext, uint16_t *palette)
{
    uint32_t *src32 =(uint32_t *)src;
    uint32_t *dst32 =(uint32_t *)dst;
    unsigned odd = 0;

    while (height--)
    {
        int width = wid_64;

        while (width--)
        {
            uint32_t abcd = m64p_swap32(src32[odd]);
            uint32_t efgh = m64p_swap32(src32[!odd]);
            uint32_t pix  = width + 1;

            ALOWORD(pix) = ror16(*(uint16_t *)((uint8_t*)palette + ((abcd >> 15) & 0x1FE)), 8);
            pix = pix << 16;
            ALOWORD(pix) = ror16(*(uint16_t *)((uint8_t*)palette + ((abcd >> 23) & 0x1FE)), 8);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t *)((uint8_t*)palette + (2 *(uint16_t)abcd & 0x1FE)), 8);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t *)((uint8_t*)palette + ((abcd >> 7) & 0x1FE)), 8);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t *)((uint8_t*)palette + ((efgh >> 15) & 0x1FE)), 8);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t *)((uint8_t*)palette + ((efgh >> 23) & 0x1FE)), 8);
            *dst32++ = pix;

            ALOWORD(pix) = ror16(*(uint16_t *)((uint8_t*)palette + (2 *(uint16_t)efgh & 0x1FE)), 8);
            pix <<= 16;
            ALOWORD(pix) = ror16(*(uint16_t *)((uint8_t*)palette + ((efgh >> 7) & 0x1FE)), 8);
            *dst32++ = pix;

            src32 += 2;
        }

        src32 =(uint32_t *)((uint8_t*)src32 + line);
        dst32 =(uint32_t *)((uint8_t*)dst32 + ext);
        odd ^= 1;
    }
}

static INLINE void load8bIA4(uint8_t *src, uint8_t *dst, int wid_64, int height, int line, int ext)
{
    uint32_t *src32 =(uint32_t *)src;
    uint32_t *dst32 =(uint32_t *)dst;
    unsigned odd = 0;

    while (height--)
    {
        int width = wid_64;

        while(width--)
        {
            uint32_t ab = src32[odd];
            uint32_t cd = src32[!odd];

            *dst32++ = (16 * ab & 0xF0F0F0F0) | ((ab >> 4) & 0xF0F0F0F);
            *dst32++ = (16 * cd & 0xF0F0F0F0) | ((cd >> 4) & 0xF0F0F0F);

            src32 += 2;
        }

        src32 =(uint32_t *)((uint8_t*)src32 + line);
        dst32 =(uint32_t *)((uint8_t*)dst32 + ext);
        odd ^= 1;
    }
}

static INLINE void load8bI(uint8_t *src, uint8_t *dst, int wid_64, int height, int line, int ext)
{
    uint32_t *src32 =(uint32_t *)src;
    uint32_t *dst32 =(uint32_t *)dst;
    unsigned odd = 0;

    while (height--)
    {
        int width = wid_64;

        while (width--)
        {
            *dst32++ = src32[odd];
            *dst32++ = src32[!odd];
            src32 += 2;
        }

        src32 =(uint32_t *)((uint8_t*)src32 + line);
        dst32 =(uint32_t *)((uint8_t*)dst32 + ext);
        odd ^= 1;
    }
}


static INLINE void load16bRGBA(uint8_t *src, uint8_t *dst, int wid_64, int height, int line, int ext)
{
    uint32_t *src32 =(uint32_t*)src;
    uint32_t *dst32 =(uint32_t*)dst;
    unsigned odd = 0;

    while (height--)
    {
        int width = wid_64;

        while (width--)
        {
            uint32_t ab = m64p_swap32(src32[odd]);
            uint32_t cd = m64p_swap32(src32[!odd]);

            ALOWORD(ab) = ror16((uint16_t)ab, 1);
            ALOWORD(cd) = ror16((uint16_t)cd, 1);
            ab = ror32(ab, 16);
            cd = ror32(cd, 16);
            ALOWORD(ab) = ror16((uint16_t)ab, 1);
            ALOWORD(cd) = ror16((uint16_t)cd, 1);

            *dst32++ = ab;
            *dst32++ = cd;

            src32 += 2;
        }

        src32 =(uint32_t*)&src[(line +(uintptr_t)src32 -(uintptr_t)src) & 0xFFF];
        dst32 =(uint32_t*)((uint8_t*)dst32 + ext);

        odd ^= 1;
    }
}

/* 16-bit texels through the TLUT, as the RDP reads them with it on: each
 * texel's upper byte the palette index; @rot turns the palette's entries
 * into ARGB1555 (1) or IA88 (8) */
static INLINE void load16bTLUT(uint8_t *src, uint8_t *dst, int wid_64, int height, int line, int ext,
      const uint16_t *palette, unsigned rot)
{
    uint32_t *src32 =(uint32_t*)src;
    uint16_t *dst16 =(uint16_t*)dst;
    unsigned odd = 0;

    while (height--)
    {
        int width = wid_64;

        while (width--)
        {
            uint32_t ab = m64p_swap32(src32[odd]);
            uint32_t cd = m64p_swap32(src32[!odd]);

            *dst16++ = ror16(palette[ab >> 24], rot);
            *dst16++ = ror16(palette[(ab >> 8) & 0xff], rot);
            *dst16++ = ror16(palette[cd >> 24], rot);
            *dst16++ = ror16(palette[(cd >> 8) & 0xff], rot);

            src32 += 2;
        }

        src32 =(uint32_t*)&src[(line +(uintptr_t)src32 -(uintptr_t)src) & 0xFFF];
        dst16 =(uint16_t*)((uint8_t*)dst16 + ext);

        odd ^= 1;
    }
}

static INLINE void load16bIA(uint8_t *src, uint8_t *dst, int wid_64, int height, int line, int ext)
{
    uint32_t *src32 =(uint32_t *)src;
    uint32_t *dst32 =(uint32_t *)dst;
    unsigned odd = 0;

    while (height--)
    {
        int width = wid_64;

        while (width--)
        {
            *dst32++ = src32[odd];
            *dst32++ = src32[!odd];

            src32 += 2;
        }

        src32 =(uint32_t*)((uint8_t*)src32 + line);
        dst32 =(uint32_t*)((uint8_t*)dst32 + ext);

        odd ^= 1;
    }
}

static uint32_t LoadNone(uintptr_t dst, uintptr_t src, int wid_64, int height, int line, int real_width, int tile)
{
    (void)dst;
    (void)src;
    (void)wid_64;
    (void)height;
    (void)line;
    (void)real_width;
    (void)tile;

    return GR_TEXFMT_ARGB_1555;
}

//****************************************************************
// Size: 0, Format: 2

static uint32_t Load4bCI(uintptr_t dst, uintptr_t src, int wid_64, int height, int line, int real_width, int tile)
{
    int ext;
    uintptr_t palette;

    if (wid_64 < 1)
        wid_64 = 1;
    if (height < 1)
        height = 1;
    ext = (real_width - (wid_64 << 4));

    if (rdp.tlut_mode == 0)
    {
        //in tlut DISABLE mode load CI texture as plain intensity texture instead of palette dereference.
        //Thanks to angrylion for the advice
        //The palette's number is the upper half of each texel
        const uint32_t upper = (g_gdp.tile[tile].palette & 0xF) * 0x10101010;
        uint32_t *tex        = (uint32_t*)dst;
        uint32_t left        = (uint32_t)MAX(real_width, 0) * height >> 2;
        load4bI ((uint8_t *)src,(uint8_t *)dst, wid_64, height, line, ext);
        for (; left; left--, tex++)
           *tex = (*tex & 0x0F0F0F0F) | upper;
        return /*(0 << 16) | */GR_TEXFMT_ALPHA_8;
    }

    palette =(uintptr_t)(rdp.pal_8 + (g_gdp.tile[tile].palette << 4));
    if (rdp.tlut_mode == 2)
    {
        ext *= 2; /* can be negative */
        load4bCI ((uint8_t *)src,(uint8_t *)dst, wid_64, height, line, ext,(uint16_t *)palette);

        return (1 << 16) | GR_TEXFMT_ARGB_1555;
    }

    ext *= 2;
    load4bIAPal ((uint8_t *)src,(uint8_t *)dst, wid_64, height, line, ext,(uint16_t *)palette);
    return (1 << 16) | GR_TEXFMT_ALPHA_INTENSITY_88;
}

//****************************************************************
// Size: 0, Format: 3
//
// ** BY GUGAMAN **

static uint32_t Load4bIA(uintptr_t dst, uintptr_t src, int wid_64, int height, int line, int real_width, int tile)
{
    int ext;
    if (rdp.tlut_mode != 0)
        return Load4bCI (dst, src, wid_64, height, line, real_width, tile);

    if (wid_64 < 1) wid_64 = 1;
    if (height < 1) height = 1;
    ext = (real_width - (wid_64 << 4)) << 1;
    load4bIA ((uint8_t *)src,(uint8_t *)dst, wid_64, height, line, ext);
    return (1 << 16) | GR_TEXFMT_ALPHA_INTENSITY_88;
}

//****************************************************************
// Size: 0, Format: 4

static uint32_t Load4bI(uintptr_t dst, uintptr_t src, int wid_64, int height, int line, int real_width, int tile)
{
    int ext;
    if (rdp.tlut_mode != 0)
        return Load4bCI (dst, src, wid_64, height, line, real_width, tile);

    if (wid_64 < 1)
        wid_64 = 1;
    if (height < 1)
        height = 1;
    ext = (real_width - (wid_64 << 4));
    load4bI ((uint8_t *)src,(uint8_t *)dst, wid_64, height, line, ext);

    return /*(0 << 16) | */GR_TEXFMT_ALPHA_INTENSITY_44;
}

//****************************************************************
// Size: 0, Format: 0

static uint32_t Load4bSelect(uintptr_t dst, uintptr_t src, int wid_64, int height, int line, int real_width, int tile)
{
    if (rdp.tlut_mode == 0)
        return Load4bI (dst, src, wid_64, height, line, real_width, tile);

    return Load4bCI (dst, src, wid_64, height, line, real_width, tile);
}



//****************************************************************
// Size: 1, Format: 2
//

static uint32_t Load8bCI(uintptr_t dst, uintptr_t src, int wid_64, int height, int line, int real_width, int tile)
{
    int ext;
    unsigned short *palette;

    if (wid_64 < 1)
        wid_64 = 1;
    if (height < 1)
        height = 1;

    ext = (real_width - (wid_64 << 3));
    palette = (unsigned short*)rdp.pal_8;

    switch (rdp.tlut_mode)
    {
       case 0:
          //palette is not used
          //in tlut DISABLE mode load CI texture as plain intensity texture instead of palette dereference.
          //Thanks to angrylion for the advice
          load8bI ((uint8_t *)src,(uint8_t *)dst, wid_64, height, line, ext);
          return /*(0 << 16) | */GR_TEXFMT_ALPHA_8;
       case 2: //color palette
          ext *= 2; /* can be negative */
          load8bCI ((uint8_t *)src,(uint8_t *)dst, wid_64, height, line, ext, palette);
          return (1 << 16) | GR_TEXFMT_ARGB_1555;
       default: /*IA palette */
          ext *= 2;
          load8bIA8 ((uint8_t *)src,(uint8_t *)dst, wid_64, height, line, ext, palette);
          return (1 << 16) | GR_TEXFMT_ALPHA_INTENSITY_88;
    }
}

//****************************************************************
// Size: 1, Format: 3
//
// ** by Gugaman **

static uint32_t Load8bIA(uintptr_t dst, uintptr_t src, int wid_64, int height, int line, int real_width, int tile)
{
    int ext;
    if (rdp.tlut_mode != 0)
        return Load8bCI (dst, src, wid_64, height, line, real_width, tile);

    if (wid_64 < 1) wid_64 = 1;
    if (height < 1) height = 1;
    ext = (real_width - (wid_64 << 3));
    load8bIA4 ((uint8_t *)src,(uint8_t *)dst, wid_64, height, line, ext);
    return /*(0 << 16) | */GR_TEXFMT_ALPHA_INTENSITY_44;
}

//****************************************************************
// Size: 1, Format: 4
//
// ** by Gugaman **

static uint32_t Load8bI(uintptr_t dst, uintptr_t src, int wid_64, int height, int line, int real_width, int tile)
{
    int ext;
    if (rdp.tlut_mode != 0)
        return Load8bCI (dst, src, wid_64, height, line, real_width, tile);

    if (wid_64 < 1) wid_64 = 1;
    if (height < 1) height = 1;
    ext = (real_width - (wid_64 << 3));
    load8bI ((uint8_t *)src,(uint8_t *)dst, wid_64, height, line, ext);
    return /*(0 << 16) | */GR_TEXFMT_ALPHA_8;
}


//****************************************************************
// Size: 2, Format: 0
//

/* size 2 with the TLUT on: an RGBA16 palette (TT_RGBA16), else IA16 */
static uint32_t Load16bTLUT(uintptr_t dst, uintptr_t src, int wid_64, int height, int line, int ext)
{
    if (rdp.tlut_mode == 2)
    {
        load16bTLUT((uint8_t *)src, (uint8_t *)dst, wid_64, height, line, ext, rdp.pal_8, 1);
        return (1 << 16) | GR_TEXFMT_ARGB_1555;
    }
    load16bTLUT((uint8_t *)src, (uint8_t *)dst, wid_64, height, line, ext, rdp.pal_8, 8);
    return (1 << 16) | GR_TEXFMT_ALPHA_INTENSITY_88;
}

static uint32_t Load16bRGBA(uintptr_t dst, uintptr_t src, int wid_64, int height, int line, int real_width, int tile)
{
    int ext;
    if (wid_64 < 1)
        wid_64 = 1;
    if (height < 1)
        height = 1;
    ext = (real_width - (wid_64 << 2)) * 2;

    if (rdp.tlut_mode)
        return Load16bTLUT(dst, src, wid_64, height, line, ext);

    load16bRGBA((uint8_t *)src,(uint8_t *)dst, wid_64, height, line, ext);

    return (1 << 16) | GR_TEXFMT_ARGB_1555;
}

//****************************************************************
// Size: 2, Format: 3
//
// ** by Gugaman/Dave2001 **

static uint32_t Load16bIA(uintptr_t dst, uintptr_t src, int wid_64, int height, int line, int real_width, int tile)
{
    int ext;
    if (wid_64 < 1)
        wid_64 = 1;
    if (height < 1)
        height = 1;
    ext = (real_width - (wid_64 << 2)) * 2;

    if (rdp.tlut_mode)
        return Load16bTLUT(dst, src, wid_64, height, line, ext);

    load16bIA((uint8_t *)src,(uint8_t *)dst, wid_64, height, line, ext);

    return (1 << 16) | GR_TEXFMT_ALPHA_INTENSITY_88;
}

//****************************************************************
// Size: 2, Format: 1
//


//****************************************************************
// Size: 2, Format: 1
//

static uint32_t Load16bYUV(uintptr_t dst, uintptr_t src,
                           int wid_64, int height, int line, int real_width, int tile)
{
    const int mode  = rdp_yuv_mode(gDP.otherMode.h, tile != rdp.cur_tile);
    const int width = MIN(real_width, wid_64 << 3);
    uint32_t *tex   = (uint32_t*)dst;
    int s, t;

    for (t = 0; t < height; t++, tex += real_width)
    {
        const uint32_t at = g_gdp.tile[tile].tmem + t * g_gdp.tile[tile].line;
        for (s = 0; s < width; s++)
        {
            const uint32_t c = rdp_yuv_texel(g_gdp.tmem, at, s, t);
            const uint32_t p = rdp_yuv_rgba(c, mode, g_gdp.k0, g_gdp.k1, g_gdp.k2, g_gdp.k3);
            tex[s] = (p & 0xFF00FF00) | (p & 0xFF) << 16 | (p >> 16 & 0xFF);
        }
    }
    return (2 << 16) | GR_TEXFMT_ARGB_8888;
}

//****************************************************************
// Size: 2, Formats: 2 and 4
//
// Without a palette the first byte is red and blue, the second green and alpha

static uint32_t Load16bCI(uintptr_t dst, uintptr_t src, int wid_64, int height, int line, int real_width, int tile)
{
    const uint8_t *tmem = (const uint8_t*)g_gdp.tmem;
    uint32_t from       = (uint32_t)(src - (uintptr_t)g_gdp.tmem);
    uint32_t *tex       = (uint32_t*)dst;
    int s, t, width;

    if (rdp.tlut_mode)
        return Load16bRGBA(dst, src, wid_64, height, line, real_width, tile);

    if (wid_64 < 1)
        wid_64 = 1;
    width = MIN(real_width, wid_64 << 2);

    for (t = 0; t < height; t++, tex += real_width, from += (wid_64 << 3) + line)
        for (s = 0; s < width; s++)
        {
            const uint32_t at = ((from + s * 2) ^ ((t & 1) << 2)) & 0xFFE;
            tex[s] = ((uint32_t)tmem[at + 1] << 8 | tmem[at]) * 0x10001u;
        }
    return (2 << 16) | GR_TEXFMT_ARGB_8888;
}


//****************************************************************
// Size: 2, Format: 0
//
// Load 32bit RGBA texture
// Based on sources of angrylion's software plugin.
//
static uint32_t Load32bRGBA(uintptr_t dst, uintptr_t src, int wid_64, int height, int line, int real_width, int tile)
{
    uint32_t s, t;
    const uint32_t tbase = (src -(uintptr_t)g_gdp.tmem) >> 1;
    const uint32_t width = MAX(1, wid_64 << 1);
    const int ext        = real_width - width;
    uint32_t *tex        = (uint32_t*)dst;

    line = width + (line>>2);

    if (height < 1)
        height = 1;

    for (t = 0; t <(uint32_t)height; t++)
    {
       const uint16_t *tmem16 =(uint16_t*)g_gdp.tmem;
       uint32_t tline         = tbase + line * t;
       uint32_t xorval        = (t & 1) ? 3 : 1;
       for (s = 0; s < width; s++)
       {
          uint32_t taddr = ((tline + s) ^ xorval) & 0x3ff;
          uint16_t rg    = tmem16[taddr];
          uint16_t ba    = tmem16[taddr|0x400];
          uint32_t c     = ((ba&0xFF)<<24) | (rg << 8) | (ba>>8);
          *tex++ = c;
       }
       tex += ext;
    }

    /* (a texture that is to be modified stays 32-bit: the modifications
     * work on eight bits a channel) */
    return (2 << 16) | GR_TEXFMT_ARGB_8888;
}

//****************************************************************
// LoadTile for 32bit RGBA texture
// Based on sources of angrylion's software plugin.
//
void LoadTile32b(uint32_t tile, uint32_t ul_s, uint32_t ul_t, uint32_t width, uint32_t height)
{
    uint32_t j;
    const uint32_t line  = g_gdp.tile[tile].line << 2;
    const uint32_t tbase = g_gdp.tile[tile].tmem << 2;
    const uint32_t addr  = g_gdp.ti_address >> 2;
    const uint32_t* src  = (const uint32_t*)gfx_info.RDRAM;
    uint16_t *tmem16     =(uint16_t*)g_gdp.tmem;

    for (j = 0; j < height; j++)
    {
       uint32_t i;
       uint32_t  tline = tbase + line * j;
       uint32_t      s = ((j + ul_t) * g_gdp.ti_width) + ul_s;
       uint32_t xorval = (j & 1) ? 3 : 1;

       for (i = 0; i < width; i++)
       {
          uint32_t c = src[(addr + s + i) & (BMASK >> 2)];
          uint32_t ptr = ((tline + i) ^ xorval) & 0x3ff;
          tmem16[ptr] = c >> 16;
          tmem16[ptr|0x400] = c & 0xffff;
       }
    }
}

//****************************************************************
// LoadBlock for 32bit RGBA texture
// Based on sources of angrylion's software plugin.
//
void LoadBlock32b(uint32_t tile, uint32_t ul_s,
                  uint32_t ul_t, uint32_t lr_s, uint32_t dxt)
{
    const uint32_t * src       = (const uint32_t*)gfx_info.RDRAM;
    const uint32_t tb          = g_gdp.tile[tile].tmem << 2;
    const uint32_t tiwindwords = g_gdp.ti_width;
    const uint32_t slindwords  = ul_s;
    const uint32_t line        = g_gdp.tile[tile].line << 2;
    uint16_t *tmem16           =(uint16_t*)g_gdp.tmem;
    uint32_t addr              = g_gdp.ti_address >> 2;
    uint32_t width             = (lr_s - ul_s + 1) << 2;

    if (width & 7)
        width = (width & (~7)) + 8;

    if (dxt != 0)
    {
        uint32_t i;
        uint32_t t    = 0;
        uint32_t j    = 0;
        uint32_t oldt = 0;

        addr += (ul_t * tiwindwords) + slindwords;

        for (i = 0; i < width; i += 2)
        {
           uint32_t c, ptr;

           oldt = t;
           t = ((j >> 11) & 1) ? 3 : 1;
           if (t != oldt)
              i += line;
           ptr = ((tb + i) ^ t) & 0x3ff;
           c = src[(addr + i) & (BMASK >> 2)];
           tmem16[ptr] = c >> 16;
           tmem16[ptr|0x400] = c & 0xffff;
           ptr = ((tb+ i + 1) ^ t) & 0x3ff;
           c = src[(addr + i + 1) & (BMASK >> 2)];
           tmem16[ptr] = c >> 16;
           tmem16[ptr|0x400] = c & 0xffff;
           j += dxt;
        }
    }
    else
    {
        uint32_t i;
        addr += (ul_t * tiwindwords) + slindwords;

        for (i = 0; i < width; i ++)
        {
            uint32_t ptr = ((tb + i) ^ 1) & 0x3ff;
            uint32_t c = src[(addr + i) & (BMASK >> 2)];
            tmem16[ptr] = c >> 16;
            tmem16[ptr|0x400] = c & 0xffff;
        }
    }
}

texfunc load_table[4][5] = { // [size][format]
                             { Load4bSelect, LoadNone,   Load4bCI,    Load4bIA,  Load4bI  },
                             { Load8bCI,     LoadNone,   Load8bCI,    Load8bIA,  Load8bI  },
                             { Load16bRGBA,  Load16bYUV, Load16bCI,   Load16bIA, Load16bCI },
                             { Load32bRGBA,  LoadNone,   LoadNone,    LoadNone,  LoadNone }
                           };
