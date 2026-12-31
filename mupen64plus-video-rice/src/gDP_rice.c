#include <stdint.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "osal_preproc.h"
#include "Config.h"
#include "ConvertImage.h"
#include "FrameBuffer.h"
#include "RiceImage.h"
#include "RenderBase.h"
#include "RiceGLState.h"
#include "Timing.h"
#include "Video.h"

#include "../../Graphics/GBI.h"
#include "../../Graphics/RDP/gDP_funcs_prot.h"
#include "../../Graphics/RDP/rdp_yuv.h"
#include "../../Graphics/RDP/rdp_load.h"
#include "../../Graphics/image_convert.h"
#include "../../Graphics/rdp_coverage.h"

static INLINE void UnswapCopy( void *src, void *dest, uint32_t numBytes )
{
   /* copy leading bytes */
   int leadingBytes = ((uintptr_t)src) & 3;
   int numDWords;
   int trailingBytes;
   if (leadingBytes != 0)
   {
      int i;
      leadingBytes = 4-leadingBytes;
      if ((unsigned int)leadingBytes > numBytes)
         leadingBytes = numBytes;
      numBytes -= leadingBytes;

#ifdef MSB_FIRST
      src = (void *)((uintptr_t)src);
#else
      src = (void *)((uintptr_t)src ^ 3);
#endif
      for (i = 0; i < leadingBytes; i++)
      {
         *(uint8_t *)(dest) = *(uint8_t *)(src);
         dest = (void *)((uintptr_t)dest+1);
         src  = (void *)((uintptr_t)src -1);
      }
      src = (void *)((uintptr_t)src+5);
   }

   /* copy dwords */
   numDWords = numBytes >> 2;
   while (numDWords--)
   {
      uint32_t dword;
      memcpy(&dword, src, 4);               /* src aligned, dest after the leading bytes not */
      dword = ((dword<<24)|((dword<<8)&0x00FF0000)|((dword>>8)&0x0000FF00)|(dword>>24));
      memcpy(dest, &dword, 4);
      dest = (void *)((uintptr_t)dest+4);
      src  = (void *)((uintptr_t)src +4);
   }

   /* copy trailing bytes */
   trailingBytes = numBytes & 3;
   if (trailingBytes)
   {
    int i;
#ifdef MSB_FIRST
      src = (void *)((uintptr_t)src);
#else
      src = (void *)((uintptr_t)src ^ 3);
#endif
      for (i = 0; i < trailingBytes; i++)
      {
         *(uint8_t *)(dest) = *(uint8_t *)(src);
         dest = (void *)((uintptr_t)dest+1);
         src  = (void *)((uintptr_t)src -1);
      }
   }
}

static INLINE void DWordInterleave( void *mem, uint32_t numDWords )
{
    int tmp;
    while( numDWords-- )
    {
        tmp = *(int *)((uintptr_t)mem + 0);
        *(int *)((uintptr_t)mem + 0) = *(int *)((uintptr_t)mem + 4);
        *(int *)((uintptr_t)mem + 4) = tmp;
        mem = (void *)((uintptr_t)mem + 8);
    }
}

static INLINE void QWordInterleave( void *mem, uint32_t numDWords )
{
   numDWords >>= 1; /* qwords */
   while( numDWords-- )
   {
      int tmp0, tmp1;
      tmp0 = *(int *)((uintptr_t)mem + 0);
      tmp1 = *(int *)((uintptr_t)mem + 4);
      *(int *)((uintptr_t)mem + 0) = *(int *)((uintptr_t)mem + 8);
      *(int *)((uintptr_t)mem + 8) = tmp0;
      *(int *)((uintptr_t)mem + 4) = *(int *)((uintptr_t)mem + 12);
      *(int *)((uintptr_t)mem + 12) = tmp1;
      mem = (void *)((uintptr_t)mem + 16);
   }
}

static void SetTmemFlag(uint32_t tmemAddr, uint32_t size)
{
    /* g_TmemFlag has TMEM_FLAG_COUNT 32-bit words. index comes from a
     * 9-bit tmem address so it is in range on its own, but index + (size>>5)
     * is driven by guest tile dimensions and can run past the array; bound
     * every access below to keep the writes in-bounds. */
    const uint32_t TMEM_FLAG_COUNT = sizeof(g_TmemFlag) / sizeof(g_TmemFlag[0]);
    uint32_t index    = tmemAddr>>5;
    uint32_t bitIndex = (tmemAddr&0x1F);

    if( index >= TMEM_FLAG_COUNT )
        return;

    if( bitIndex == 0 )
    {
        uint32_t i;
        for( i=0; i< (size>>5) && (index+i) < TMEM_FLAG_COUNT; i++ )
        {
            g_TmemFlag[index+i] = 0;
        }

        if( (size&0x1F) != 0 && (index+i) < TMEM_FLAG_COUNT )
        {
            /* ErrorMsg("Check me: tmemaddr=%X, size=%x", tmemAddr, size); */
            g_TmemFlag[index+i] &= ~((1u<<(size&0x1F))-1);
        }

        g_TmemFlag[index] |= 1;
    }
    else
    {
        if( bitIndex + size <= 0x1F )
        {
            uint32_t val = g_TmemFlag[index];
            uint32_t mask = (1u<<(bitIndex))-1;
            mask |= ~((1u<<(bitIndex + size))-1);
            val &= mask;
            val |= (1u<<bitIndex);
            g_TmemFlag[index] = val;
        }
        else
        {
            /* ErrorMsg("Check me: tmemaddr=%X, size=%x", tmemAddr, size); */
            uint32_t val = g_TmemFlag[index];
            uint32_t mask = (1u<<bitIndex)-1;
            val &= mask;
            val |= (1u<<bitIndex);
            g_TmemFlag[index] = val;
            index++;
            size -= (0x20-bitIndex);

            if( index < TMEM_FLAG_COUNT )
            {
                uint32_t i;
                for( i=0; i< (size>>5) && (index+i) < TMEM_FLAG_COUNT; i++ )
                {
                    g_TmemFlag[index+i] = 0;
                }

                if( (size&0x1F) != 0 && (index+i) < TMEM_FLAG_COUNT )
                {
                    /* ErrorMsg("Check me: tmemaddr=%X, size=%x", tmemAddr, size); */
                    g_TmemFlag[index+i] &= ~((1u<<(size&0x1F))-1);
                }
            }
        }
    }
}

/* the fill colour written into an image of RDRAM at addr, width pixels
   a row of bytes 2 (16 bits) or 1 (8 bits), from (ulx, uly) up to but not
   through (lrx, lry); nothing past RDRAM's end */
static void FillRDRAM(uint32_t addr, uint32_t width, uint32_t bytes,
      uint32_t ulx, uint32_t uly, uint32_t lrx, uint32_t lry)
{
   uint8_t *rdram = (uint8_t*)gfx_info.RDRAM;
   uint32_t i, j;

   for (i = uly; i < lry; i++)
      for (j = ulx; j < lrx; j++)
      {
         uint32_t a = addr + (i * width + j) * bytes;
         if (a >= g_dwRamSize || g_dwRamSize - a < bytes)
            break;                          /* the rest of the row past it too */
         if (bytes == 2)
            *(uint16_t*)(rdram + (a ^ 2)) = (uint16_t)gRDP.originalFillColor;
         else
            rdram[a ^ 3] = (uint8_t)gRDP.originalFillColor;
      }
}

/* a rectangle drawn, into the bounds of what was: the least left and
   top, the greatest right and bottom (none yet: -1) */
static void Rendered(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry)
{
   status.leftRendered   = status.leftRendered   < 0 ? ulx : MIN(ulx, status.leftRendered);
   status.topRendered    = status.topRendered    < 0 ? uly : MIN(uly, status.topRendered);
   status.rightRendered  = status.rightRendered  < 0 ? lrx : MAX(lrx, status.rightRendered);
   status.bottomRendered = status.bottomRendered < 0 ? lry : MAX(lry, status.bottomRendered);
}

void ricegDPSetScissor(void *data, 
      uint32_t mode, float ulx, float uly, float lrx, float lry )
{
   ScissorType *tempScissor = (ScissorType*)data;

   tempScissor->mode = mode;
   tempScissor->x0   = ulx;
   tempScissor->y0   = uly;
   tempScissor->x1   = lrx;
   tempScissor->y1   = lry;
}

void ricegDPSetFillColor(uint32_t c)
{
   DP_Timing(DLParser_SetFillColor);
   gRDP.fillColor = Convert555ToRGBA(c);
}

void ricegDPSetFogColor(uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
   DP_Timing(DLParser_SetFogColor);
   RiceGL_SetFogColor(r, g, b, a);
}

void ricegDPFillRect(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry )
{

   /* Note, in some modes, the right/bottom lines aren't drawn */

   if( gRDP.otherMode.cycle_type >= G_CYC_COPY )
   {
      ++lrx;
      ++lry;
      /* a pixel of 32 bits is the fill color as it is, two of 16 are in it */
      if (g_CI.dwSize == G_IM_SIZ_32b)
         gRDP.fillColor = 0xff000000 | gRDP.originalFillColor >> 8;
      else
         gRDP.fillColor = Convert555ToRGBA((uint16_t)gRDP.originalFillColor);
   }
   /* one cycle or two: only such a rectangle can draw coverage */
   else if (RDPCVG_MAY_DRAW_COVERAGE(gRDP.otherMode._u32[0]))
      rice_coverage_fill(ulx, uly, lrx, lry);

   /* TXTRBUF_DETAIL_DUMP(DebuggerAppendMsg("FillRect: X0=%d, Y0=%d, X1=%d, Y1=%d, Color=0x%08X", ulx, uly, lrx, lry, gRDP.originalFillColor);); */

   /* Skip this */
   if( status.bHandleN64RenderTexture && options.enableHackForGames == HACK_FOR_BANJO_TOOIE )
      return;

   /* (the depth image's place can have another in it, but for a clear's color) */
   if (IsUsedAsDI(g_CI.dwAddr) && (!RiceImage_Wanted() || gRDP.originalFillColor == 0xFFFCFFFC))
   {
      /* the depth buffer cleared, all of it, whatever part is filled:
         GoldenEye's double depth buffer included */
      RiceGL_ClearBuffer(false, true);

      if( g_curRomInfo.bEmulateClear )
      {
         /* Emulating Clear, by write the memory in RDRAM */
         FillRDRAM(g_CI.dwAddr, g_CI.dwWidth, 2, ulx, uly, lrx, lry);
      }
   }
   else if (RiceImage_Wanted())
   {
      if (!status.bCIBufferIsRendered)
         RiceFB_ActiveTextureBuffer();
      RiceRender_FillRect(ulx, uly, lrx, lry, gRDP.otherMode.cycle_type == G_CYC_FILL ? gRDP.fillColor : gRDP.primitiveColor);
   }
   else if( status.bHandleN64RenderTexture )
   {
      if( !status.bCIBufferIsRendered )
         RiceFB_ActiveTextureBuffer();

      Rendered(ulx, uly, lrx, lry);
      g_pRenderTextureInfo->maxUsedHeight = MAX(g_pRenderTextureInfo->maxUsedHeight, (int)lry);

      if( status.bDirectWriteIntoRDRAM || ( ulx ==0 && uly == 0 && (lrx == g_pRenderTextureInfo->N64Width || lrx == g_pRenderTextureInfo->N64Width-1 ) ) )
      {
         FillRDRAM(g_pRenderTextureInfo->CI_Info.dwAddr, g_pRenderTextureInfo->N64Width,
               g_pRenderTextureInfo->CI_Info.dwSize == G_IM_SIZ_16b ? 2 : 1, ulx, uly, lrx, lry);

         status.bFrameBufferDrawnByTriangles = false;
      }
      else
      {
         status.bFrameBufferDrawnByTriangles = true;
      }
      status.bFrameBufferDrawnByTriangles = true;

      if( !status.bDirectWriteIntoRDRAM )
      {
         status.bFrameBufferIsDrawn = true;

         /* if( ulx ==0 && uly ==0 && (lrx == g_pRenderTextureInfo->N64Width || lrx == g_pRenderTextureInfo->N64Width-1 ) && gRDP.fillColor == 0) */
         /* { */
         /* CRender::g_pRender->ClearBuffer(true,false); */
         /* } */
         /* else */
         {
            if( gRDP.otherMode.cycle_type == G_CYC_FILL )
            {
               RiceRender_FillRect(ulx, uly, lrx, lry, gRDP.fillColor);
            }
            else
            {
               COLOR primColor = gRDP.primitiveColor;
               RiceRender_FillRect(ulx, uly, lrx, lry, primColor);
            }
         }
      }
   }
   else
   {
      if( frameBufferOptions.bSupportRenderTextures || frameBufferOptions.bCheckBackBufs )
      {
         if( !status.bCIBufferIsRendered ) RiceFB_ActiveTextureBuffer();

         Rendered(ulx, uly, lrx, lry);
      }

      if( gRDP.otherMode.cycle_type == G_CYC_FILL )
      {
         if( !status.bHandleN64RenderTexture || g_pRenderTextureInfo->CI_Info.dwSize == G_IM_SIZ_16b )
            RiceRender_FillRect(ulx, uly, lrx, lry, gRDP.fillColor);
      }
      else
      {
         COLOR primColor = gRDP.primitiveColor;
         /* if( RGBA_GETALPHA(primColor) != 0 ) */
         {
            RiceRender_FillRect(ulx, uly, lrx, lry, primColor);
         }
      }
   }
}

void ricegDPSetEnvColor(uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
   gRDP.colorsAreReloaded = true;
   gRDP.envColor = COLOR_RGBA(r, g, b, a); 
   gRDP.fvEnvColor[0] = r / 255.0f;
   gRDP.fvEnvColor[1] = g / 255.0f;
   gRDP.fvEnvColor[2] = b / 255.0f;
   gRDP.fvEnvColor[3] = a / 255.0f;
}

TMEMSource g_tmemSource[0x200];
uint32_t g_tmemBatch;

/* the number of a load, from 1 on */
static uint32_t NextLoad(void)
{
   static uint32_t loads;
   if (++loads == 0)
      loads = 1;
   return loads;
}

/* The color that a palette has of the 64 bits at @address, now loaded @from (16 bits)
 * on in the line that starts at the 64 bits @start: the first 16 bits at a place in
 * TMEM's upper half, if they are loaded there (rdp_load.h and rdp_yuv.h) */
static void RecordPalette(const struct gDPTile *tile, uint32_t address, uint32_t start,
      uint32_t from, uint32_t i, uint32_t odd)
{
   const uint8_t *rdram = (const uint8_t*)gfx_info.RDRAM;
   uint32_t at, first, second;

   if (tile->format == G_IM_FMT_YUV && tile->size != G_IM_SIZ_32b)
   {
      if ((i & 1) != odd)
         return;
      at     = 0x100 | ((start + (i >> 1)) & 0xFF);
      first  = address + 1;
      second = address + 3;
   }
   else
   {
      const uint32_t to  = ((start << 2) + from) & 0x7FD;
      const uint32_t top = ((to + (((odd << 1) - to) & 3)) & 0x3FF) >> 2;
      if (tile->size == G_IM_SIZ_32b)
      {
         if ((from & 2) != odd << 1)
            return;
         at    = 0x100 | top;
         first = address + 2;
      }
      else
      {
         at    = ((to >> 2) & 0x100) | top;
         first = address + (odd << 2);
      }
      second = first + 1;
   }
   if (at < 0x100 || address >= g_dwRamSize || g_dwRamSize - address < 8)
      return;
   g_wRDPTlut[(at & 0xFF) ^ 1] = (uint16_t)(rdram[first ^ 3] << 8 | rdram[second ^ 3]);
}

/* @rows rows of @texels of the image, @pitch apart in RDRAM from @address on, now
 * at the tile's place in TMEM; a block's one goes on by lines as @dxt counts them:
 * rdp_load.h has how. (A tile of 4 bits has some 16 bits from elsewhere.) */
static void RecordTMEM(const struct gDPTile *tile, uint32_t address, uint32_t texels,
      uint32_t rows, uint32_t pitch, uint32_t dxt)
{
   uint32_t loads;
   const bool wide      = tile->size == G_IM_SIZ_32b && tile->format == G_IM_FMT_RGBA;
   const bool none      = tile->format == G_IM_FMT_YUV; /* (put apart: rdp_yuv.h) */
   /* (@words of RDRAM, two to one of each half for 32 bits) */
   const uint32_t mask  = wide ? 0xFF : 0x1FF;
   const uint32_t each  = RDP_LOAD_TEXELS(g_TI.dwSize);
   const uint32_t words = (texels + each - 1) / each;
   uint32_t y = 0, i;

   if (g_TI.dwSize == G_IM_SIZ_4b) /* which hangs the RDP */
      return;
   loads = NextLoad();
   /* what is loaded over again need not be recorded first */
   if (tile->line && rows * tile->line > mask + 1 + words + tile->line)
      y = rows - (mask + 1 + words) / tile->line - 1;
   else if (!tile->line)
      y = rows ? rows - 1 : 0;
   for (; y < rows; y++)
      for (i = 0; i < words; i++)
      {
         const uint32_t line = y + ((i * dxt) >> 11);
         const uint32_t from = RDP_LOAD_SHORT(tile->size, i * each);
         const uint32_t at   = (tile->tmem + line * tile->line + (none ? i >> 1 : from >> 2)) & mask;
         TMEMSource *s       = &g_tmemSource[wide ? at | (((from >> 1) ^ line) & 1) << 8 : at];
         s->address = address + y * pitch + (i << 3);
         s->load    = none ? 0 : loads;
         s->batch   = g_tmemBatch;
         s->swapped = !wide && (line & 1);
         s->wide    = wide;
         s->color   = 0;
         if (none)
            g_tmemSource[at ^ 0x100] = *s;
         RecordPalette(tile, s->address, tile->tmem + line * tile->line, from, i, line & 1);
      }
}

void ricegDPLoadBlock( uint32_t tileno, uint32_t uls, uint32_t ult,
      uint32_t lrs, uint32_t dxt )
{
   TileAdditionalInfo *tileinfo   = &gRDP.tilesinfo[tileno];
   uint32_t size;
   TMEMLoadMapInfo *info;
   int i;
   struct gDPTile            *tile       = &gDP.tiles[tileno];

   tileinfo->bForceWrapS = tileinfo->bForceWrapT = tileinfo->bForceClampS = tileinfo->bForceClampT = false;

   size = lrs+1;

   if( tile->size == G_IM_SIZ_32b )
      size<<=1;

   RiceImage_Load(tile->tmem, (((lrs - uls + 1) << tile->size >> 1) + 7) >> 3,
         g_TI.dwAddr + ult * g_TI.bpl + (uls << g_TI.dwSize >> 1), RDP_IMAGE_BLOCK, g_TI.dwSize);

   SetTmemFlag(tile->tmem, size>>2);

   info = &g_tmemLoadAddrMap[tile->tmem];

   info->bSwapped = (dxt == 0? true : false);

   info->sl = tileinfo->hilite_sl = tile->lrs = uls;
   info->sh = tileinfo->hilite_sh  = tile->uls = lrs;
   info->tl = tile->lrt = ult;
   info->th = tile->ult = dxt;

   tileinfo->bSizeIsValid = false;

   for( i = 0; i<8; i++ )
   {
      if( gDP.tiles[i].tmem == tile->tmem )
         tileinfo->lastTileCmd = CMD_LOADBLOCK;
   }

   info->dwLoadAddress = g_TI.dwAddr;
   info->bSetBy        = CMD_LOADBLOCK;
   info->dxt           = dxt;
   info->dwLine        = tile->line;

   info->dwFormat      = g_TI.dwFormat;
   info->dwSize        = g_TI.dwSize;
   info->dwWidth       = g_TI.dwWidth;
   info->dwTotalWords  = size;
   info->dwTmem        = tile->tmem;

   if( gDP.tiles[tileno].tmem == 0 )
   {
      if( size >= 1024 )
      {
         memcpy(&g_tmemInfo0, info, sizeof(TMEMLoadMapInfo));
         g_tmemInfo0.dwTotalWords = size>>2;
      }

      if( size == 2048 )
      {
         memcpy(&g_tmemInfo1, info, sizeof(TMEMLoadMapInfo));
         g_tmemInfo1.dwTotalWords = size>>2;
      }
   }
   else if( tile->tmem == 0x100 )
   {
      if( size == 1024 )
      {
         memcpy(&g_tmemInfo1, info, sizeof(TMEMLoadMapInfo));
         g_tmemInfo1.dwTotalWords = size>>2;
      }
   }

   if (lrs >= uls)
      RecordTMEM(tile, g_TI.dwAddr + ult * g_TI.bpl + (uls << g_TI.dwSize >> 1),
            lrs - uls + 1, 1, 0, dxt);

   g_TxtLoadBy = CMD_LOADBLOCK;


   if( options.bUseFullTMEM )
   {
      uint8_t *rdram_u8 = (uint8_t*)gfx_info.RDRAM;
      uint32_t bytes = (lrs + 1) << tile->size >> 1;
      uint32_t address = g_TI.dwAddr + ult * g_TI.bpl + (uls << g_TI.dwSize >> 1);
      uint64_t *src;
      uint64_t *dest;
      if (lrs < uls || (bytes == 0) || ((address + bytes) > g_dwRamSize) || (tile->size == G_IM_SIZ_32b && ((tile->tmem << 3) + bytes) > 4096))
      {
         return;
      }
      src = (uint64_t*)(rdram_u8 + address);
      dest = &g_Tmem.g_Tmem64bit[tile->tmem];

      if (tile->format == G_IM_FMT_YUV && tile->size == G_IM_SIZ_16b)
         rdp_yuv_load_block((uint8_t*)&g_Tmem, rdram_u8, g_dwRamSize - 1, address, bytes >> 3,
               tile->tmem, tile->line, dxt);
      /* (32 bits are together in it, and not in halves) */
      else if (tile->size != G_IM_SIZ_32b)
         rdp_load((uint8_t*)&g_Tmem, rdram_u8, g_dwRamSize - 1, address, 0, g_TI.dwSize, tile->size,
               tile->tmem, tile->line, lrs - uls + 1, 1, dxt);
      else if( dxt > 0)
      {
         uint32_t line;
         uint32_t bpl;
         uint32_t height;
         uint32_t y;

         line = (2047 + dxt) / dxt;
         bpl = line << 3;
         height = bytes / bpl;

         for (y = 0; y < height; y++)
         {
            UnswapCopy( src, dest, bpl );
            if (y & 1) QWordInterleave( dest, line );

            src += line;
            dest += line;
         }
      }
      else
      {
         UnswapCopy( src, dest, bytes );
      }
   }
}

void ricegDPLoadTile(uint32_t tileno, uint32_t uls, uint32_t ult,
      uint32_t lrs, uint32_t lrt)
{
   TileAdditionalInfo *tileinfo = &gRDP.tilesinfo[tileno];
   uint32_t bpl;
   uint32_t height;
   uint32_t line;
   int i;
   uint32_t size;
   TMEMLoadMapInfo *info;
   struct gDPTile                *tile = &gDP.tiles[tileno];
   tileinfo->bForceWrapS = tileinfo->bForceWrapT = tileinfo->bForceClampS = tileinfo->bForceClampT = false;

   if (lrt < ult)
      swapdword(&lrt, &ult);
   if (lrs < uls)
      swapdword(&lrs, &uls);

   tileinfo->hilite_sl = tile->lrs = uls;
   tileinfo->hilite_tl = tile->lrt = ult;
   tileinfo->hilite_sh = tile->uls = lrs;
   tileinfo->hilite_th = tile->ult = lrt;
   tileinfo->bSizeIsValid = true;

   /* compute block height, and bpl of source and destination */
   bpl = (lrs - uls + 1) << tile->size >> 1;
   height = lrt - ult + 1;
   line = tile->line;
   if (tile->size == G_IM_SIZ_32b)
      line <<= 1;

   RiceImage_Load(tile->tmem, tile->line * height, g_TI.dwAddr + ult * g_TI.bpl + (uls << g_TI.dwSize >> 1),
         g_TI.bpl, g_TI.dwSize);

   if (((tile->tmem << 3) + line * height) > 4096)  /* check destination ending point (TMEM is 4k bytes) */
      return;

   if( options.bUseFullTMEM )
   {
      uint8_t *rdram_u8 = (uint8_t*)gfx_info.RDRAM;
      uint32_t address;
      uint8_t *src;
      uint8_t *dest;
      uint32_t y;
      void (*Interleave)( void *mem, uint32_t numDWords );

      if( g_TI.bpl == 0 )
      {
         if( options.enableHackForGames == HACK_FOR_BUST_A_MOVE )
         {
            g_TI.bpl = 1024;        /* Hack for Bust-A-Move */
         }
         else
         {
         }
      }

      address = g_TI.dwAddr + tile->lrt * g_TI.bpl + (tile->lrs << g_TI.dwSize >> 1);
      src = &rdram_u8[address];
      dest = (uint8_t*)&g_Tmem.g_Tmem64bit[tile->tmem];

      /* the last row's end, a pitch a row, within RDRAM */
      if (address > g_dwRamSize || (height - 1) * g_TI.bpl + bpl > g_dwRamSize - address)
      {
         return;
      }

      /* Line given for 32-bit is half what it seems it should since they split the */
      /* high and low words. I'm cheating by putting them together. */
      if (tile->size == G_IM_SIZ_32b)
      {
         Interleave = QWordInterleave;
      }
      else
      {
         Interleave = DWordInterleave;
      }

      if( tile->line == 0 )
      {
         /* tile->line = 1; */
         return;
      }

      if (tile->format == G_IM_FMT_YUV && tile->size == G_IM_SIZ_16b)
         rdp_yuv_load_tile((uint8_t*)&g_Tmem, rdram_u8, g_dwRamSize - 1, address, g_TI.bpl,
               tile->tmem, line, lrs - uls + 1, height);
      /* a row a pitch apart in RDRAM, a line of 64-bit words in TMEM;
         none past TMEM's end */
      else for (y = 0; y < height; y++)
      {
         uint32_t at = (tile->tmem + y * line) << 3;
         if (at + bpl > 4096 || ((y & 1) && at + (line << 3) > 4096))
            break;
         UnswapCopy( src, dest, bpl );
         if (y & 1) Interleave( dest, line );

         src += g_TI.bpl;
         dest += line << 3;
      }
   }


   for( i = 0; i<8; i++ )
   {
      if( gDP.tiles[i].tmem == tile->tmem )
         gRDP.tilesinfo[i].lastTileCmd = CMD_LOADTILE;
   }

   size = line * height;
   SetTmemFlag(tile->tmem, size );

   info = &g_tmemLoadAddrMap[tile->tmem];

   info->dwLoadAddress = g_TI.dwAddr;
   info->dwFormat = g_TI.dwFormat;
   info->dwSize = g_TI.dwSize;
   info->dwWidth = g_TI.dwWidth;

   info->sl = uls;
   info->sh = lrs;
   info->tl = ult;
   info->th = lrt;

   info->dxt = 0;
   info->dwLine = tile->line;
   info->dwTmem = tile->tmem;
   info->dwTotalWords = size<<2;

   info->bSetBy = CMD_LOADTILE;
   info->bSwapped =false;

   RecordTMEM(tile, g_TI.dwAddr + ult * g_TI.bpl + (uls << g_TI.dwSize >> 1),
         lrs - uls + 1, height, g_TI.bpl, 0);

   g_TxtLoadBy = CMD_LOADTILE;

   if( tile->tmem == 0 )
   {
      if( size >= 256 )
      {
         memcpy(&g_tmemInfo0, info, sizeof(TMEMLoadMapInfo));
         g_tmemInfo0.dwTotalWords = size;
      }

      if( size == 512 )
      {
         memcpy(&g_tmemInfo1, info, sizeof(TMEMLoadMapInfo));
         g_tmemInfo1.dwTotalWords = size;
      }
   }
   else if( tile->tmem == 0x100 )
   {
      if( size == 256 )
      {
         memcpy(&g_tmemInfo1, info, sizeof(TMEMLoadMapInfo));
         g_tmemInfo1.dwTotalWords = size;
      }
   }
}

/* the N64's halfword at addr, within RDRAM */
static INLINE uint16_t PalEntry(const uint8_t *rdram, uint32_t addr)
{
   return *(const uint16_t*)(rdram + ((addr & (g_dwRamSize - 2)) ^ 2));
}

void ricegDPLoadTLUT(uint16_t dwCount, uint32_t tileno, uint32_t uls, uint32_t ult, uint32_t lrs, uint32_t lrt)
{
   uint8_t *rdram_u8      = (uint8_t*)gfx_info.RDRAM;
   /* Number to copy */
   uint32_t dwRDRAMOffset = 0;

   TileAdditionalInfo *tileinfo = &gRDP.tilesinfo[tileno];
   uint32_t dwPalAddress;
   uint32_t i;
   struct gDPTile            *tile     = &gDP.tiles[tileno];

   tileinfo->bForceWrapS = tileinfo->bForceWrapT = tileinfo->bForceClampS = tileinfo->bForceClampT = false;

   tileinfo->hilite_sl = tile->lrs = uls;
   tileinfo->hilite_tl = tile->lrt = ult;
   tile->uls = lrs;
   tile->ult = lrt;
   tileinfo->bSizeIsValid = true;

   tileinfo->lastTileCmd = CMD_LOADTLUT;

   dwCount = ((lrs - uls) + 1) & 0xFFF;
   RiceImage_Load(tile->tmem, dwCount, 0, 0, 0);
   dwRDRAMOffset = (uls + ult*g_TI.dwWidth) << g_TI.dwSize >> 1;
   dwPalAddress = g_TI.dwAddr + dwRDRAMOffset;

   /* each entry is at 64 bits of TMEM, from the tile's place on and round its end:
    * TLUT has those that are in its upper half (rdp_load.h; RDRAM's size is a power
    * of two) */
   {
      const uint32_t colors = RDP_LOAD_TLUT_COLORS(g_TI.dwSize, dwCount);
      const uint32_t load = NextLoad();

      for (i = 0; i < colors; i++)
      {
         const uint32_t at    = (tile->tmem + RDP_LOAD_TLUT_AT(g_TI.dwSize, tile->size, i)) & 0x1FF;
         const uint32_t from  = dwPalAddress + i * RDP_LOAD_TLUT_BYTES(g_TI.dwSize);
         const uint16_t entry = PalEntry(rdram_u8, from);
         TMEMSource *s        = &g_tmemSource[at];

         s->address = from & (g_dwRamSize - 1);
         s->load    = load;
         s->batch   = g_tmemBatch;
         s->swapped = 0;
         s->wide    = 0;
         s->color   = 1;
         if (at >= 0x100)
            g_wRDPTlut[(at - 0x100) ^ 1] = entry;
         if( options.bUseFullTMEM )
         {
            uint16_t *to = (uint16_t*)&g_Tmem.g_Tmem64bit[at];
            to[0] = to[1] = to[2] = to[3] = (uint16_t)(entry << 8 | entry >> 8);
         }
      }
   }

   g_TxtLoadBy = CMD_LOADTLUT;
}
