#include <stdint.h>
#include <string.h>

#include <retro_inline.h>

#include "N64.h"
#include "RSP.h"
#include "GBI.h"
#include "gDP.h"
#include "F3DEX2.h"
#include "Debug.h"
#include "Common.h"
#include "gSP.h"
#include "RDP.h"
#include "VI.h"
#include "OpenGL.h"

#include "../../Graphics/RSP/gSP_state.h"
#include "../../Graphics/RDP/RDP_state.h"
#include "../../Graphics/RDP/gDP_state.h"
#include "../../Graphics/rdp_coverage.h"

enum
{
   gspTexRect = 0,
   gdpTexRect,
   halfTexRect
};

void RDP_Unknown( uint32_t w0, uint32_t w1 )
{
}

void RDP_NoOp( uint32_t w0, uint32_t w1 )
{
    gln64gSPNoOp();
}

void RDP_SetCImg( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetColorImage( _SHIFTR( w0, 21,  3 ),        // fmt
                      _SHIFTR( w0, 19,  2 ),        // siz
                      _SHIFTR( w0,  0, 12 ) + 1,    // width
                      w1 );                         // img
}

void RDP_SetZImg( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetDepthImage( w1 ); // img
}

void RDP_SetTImg( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetTextureImage( _SHIFTR( w0, 21,  3),       // fmt
                        _SHIFTR( w0, 19,  2 ),      // siz
                        _SHIFTR( w0,  0, 12 ) + 1,  // width
                        w1 );                       // img
}

void RDP_SetCombine( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetCombine( _SHIFTR( w0, 0, 24 ),    // muxs0
                   w1 );                    // muxs1
}

void RDP_SetEnvColor( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetEnvColor( _SHIFTR( w1, 24, 8 ),       // r
                    _SHIFTR( w1, 16, 8 ),       // g
                    _SHIFTR( w1,  8, 8 ),       // b
                    _SHIFTR( w1,  0, 8 ) );     // a
}

void RDP_SetPrimColor( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetPrimColor( _SHIFTL( w0,  8, 5 ),      // m
                     _SHIFTL( w0,  0, 8 ),      // l
                     _SHIFTR( w1, 24, 8 ),      // r
                     _SHIFTR( w1, 16, 8 ),      // g
                     _SHIFTR( w1,  8, 8 ),      // b
                     _SHIFTR( w1,  0, 8 ) );    // a

}

void RDP_SetBlendColor( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetBlendColor( _SHIFTR( w1, 24, 8 ),     // r
                      _SHIFTR( w1, 16, 8 ),     // g
                      _SHIFTR( w1,  8, 8 ),     // b
                      _SHIFTR( w1,  0, 8 ) );   // a
}

void RDP_SetFogColor( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetFogColor( _SHIFTR( w1, 24, 8 ),       // r
                    _SHIFTR( w1, 16, 8 ),       // g
                    _SHIFTR( w1,  8, 8 ),       // b
                    _SHIFTR( w1,  0, 8 ) );     // a
}

void RDP_SetFillColor( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetFillColor( w1 );
}

/* ---- coverage the game reads back (Graphics/rdp_coverage.h) ---- */

/* a 16-bit texel of tile @_ctx from TMEM: its rows are the tile's line of
 * 64-bit words apart, and odd rows have their 32-bit words swapped */
static uint16_t tmem_texel16(const void *_ctx, uint32_t _s, uint32_t _t)
{
   const struct gDPTile *tile = (const struct gDPTile*)_ctx;
   const uint8_t *tmem = (const uint8_t*)TMEM;
   const uint32_t addr = (((tile->tmem + tile->line * _t) << 3) + ((_s ^ ((_t & 1) << 1)) << 1)) & 0xFFF;
   uint16_t v;
   memcpy(&v, tmem + addr, 2);
   return v;
}

static void clip_to_scissor(int32_t *_ulx, int32_t *_uly, int32_t *_lrx, int32_t *_lry)
{
   if (*_ulx < (int32_t)gDP.scissor.ulx) *_ulx = (int32_t)gDP.scissor.ulx;
   if (*_uly < (int32_t)gDP.scissor.uly) *_uly = (int32_t)gDP.scissor.uly;
   if (*_lrx > (int32_t)gDP.scissor.lrx) *_lrx = (int32_t)gDP.scissor.lrx;
   if (*_lry > (int32_t)gDP.scissor.lry) *_lry = (int32_t)gDP.scissor.lry;
}

/* A fill rectangle in one cycle or two, in a mode that may draw coverage
 * (gln64gDPFillRectangle): if it does, the coverage, as full coverage, in
 * RDRAM (the GPU's image of it keeps none, and a game can read it) */
RDPCVG_COLD void RDP_FillRectCoverage(int32_t _ulx, int32_t _uly, int32_t _lrx, int32_t _lry)
{
   uint32_t r, g, b;
   if (gDP.otherMode.cycleType != G_CYC_1CYCLE || !rdpcvg_draws_coverage(gDP.otherMode.l))
      return;
   r = (uint32_t)(gDP.blendColor.r * 255.0f + 0.5f);
   g = (uint32_t)(gDP.blendColor.g * 255.0f + 0.5f);
   b = (uint32_t)(gDP.blendColor.b * 255.0f + 0.5f);
   clip_to_scissor(&_ulx, &_uly, &_lrx, &_lry);
   rdpcvg_fill((uint8_t*)gfx_info.RDRAM, RDRAMSize, gDP.colorImage.address, gDP.colorImage.width,
         gDP.colorImage.size, _ulx, _uly, _lrx, _lry, (r << 16) | (g << 8) | b);
}

/* the rectangle drawn, from its command's words */
static INLINE void tex_rect_draw(uint32_t _w0, uint32_t _w1, uint32_t _w2, uint32_t _w3)
{
	gln64gDPTextureRectangle(
		_FIXED2FLOAT(_SHIFTR(_w1, 12, 12), 2),
		_FIXED2FLOAT(_SHIFTR(_w1,  0, 12), 2),
		_FIXED2FLOAT(_SHIFTR(_w0, 12, 12), 2),
		_FIXED2FLOAT(_SHIFTR(_w0,  0, 12), 2),
		_SHIFTR(_w1, 24, 3),							/* tile */
		_FIXED2FLOAT((int16_t)_SHIFTR(_w2, 16, 16), 5),	/* s */
		_FIXED2FLOAT((int16_t)_SHIFTR(_w2, 0, 16), 5),	/* t */
		_FIXED2FLOAT((int16_t)_SHIFTR(_w3, 16, 16), 10),	/* dsdx */
		_FIXED2FLOAT((int16_t)_SHIFTR(_w3, 0, 16), 10));	/* dtdy */
}

/* A texture rectangle into an 8-bit image: when it copies a 16-bit tile's
 * texels, as into that coverage, it writes them in RDRAM too; then it is
 * drawn */
static RDPCVG_COLD void tex_rect_8(uint32_t _w0, uint32_t _w1, uint32_t _w2, uint32_t _w3)
{
   const struct gDPTile *tile = &gDP.tiles[(_w1 >> 24) & 7];
   const double dsdx = (int16_t)(_w3 >> 16) / 1024.0;
   const double dtdy = (int16_t)(_w3 & 0xFFFF) / 1024.0;
   if (rdpcvg_is_texel_copy(gDP.otherMode.cycleType, gDP.otherMode.l, gDP.combine.mRGB1, gDP.combine.aRGB1,
            gDP.colorImage.size, tile->size, tile->format, dsdx, dtdy, 0))
   {
      int32_t ulx = (int32_t)((_w1 >> 14) & 0x3FF), uly = (int32_t)((_w1 >> 2) & 0x3FF);
      int32_t lrx = (int32_t)((_w0 >> 14) & 0x3FF), lry = (int32_t)((_w0 >> 2) & 0x3FF);
      const int32_t ulx0 = ulx, uly0 = uly;
      clip_to_scissor(&ulx, &uly, &lrx, &lry);
      rdpcvg_texrect_8((uint8_t*)gfx_info.RDRAM, RDRAMSize, gDP.colorImage.address, gDP.colorImage.width,
            ulx, uly, lrx, lry,
            ((int16_t)(_w2 >> 16) >> 5) - (int32_t)tile->uls + (ulx - ulx0),
            ((int16_t)(_w2 & 0xFFFF) >> 5) - (int32_t)tile->ult + (uly - uly0),
            tile->lrs - tile->uls + 1, tile->lrt - tile->ult + 1, tile->format == G_IM_FMT_IA, tmem_texel16, tile);
   }
   tex_rect_draw(_w0, _w1, _w2, _w3);
}

void RDP_FillRect( uint32_t w0, uint32_t w1 )
{
	const uint32_t ulx = _SHIFTR(w1, 14, 10);
	const uint32_t uly = _SHIFTR(w1, 2, 10);
	const uint32_t lrx = _SHIFTR(w0, 14, 10);
	const uint32_t lry = _SHIFTR(w0, 2, 10);
	if (lrx < ulx || lry < uly)
		return;
	gln64gDPFillRectangle(ulx, uly, lrx, lry);
}

void RDP_SetTile( uint32_t w0, uint32_t w1 )
{

    gln64gDPSetTile( _SHIFTR( w0, 21, 3 ),   // fmt
                _SHIFTR( w0, 19, 2 ),   // siz
                _SHIFTR( w0,  9, 9 ),   // line
                _SHIFTR( w0,  0, 9 ),   // tmem
                _SHIFTR( w1, 24, 3 ),   // tile
                _SHIFTR( w1, 20, 4 ),   // palette
                _SHIFTR( w1, 18, 2 ),   // cmt
                _SHIFTR( w1,  8, 2 ),   // cms
                _SHIFTR( w1, 14, 4 ),   // maskt
                _SHIFTR( w1,  4, 4 ),   // masks
                _SHIFTR( w1, 10, 4 ),   // shiftt
                _SHIFTR( w1,  0, 4 ) ); // shifts
}

void RDP_LoadTile( uint32_t w0, uint32_t w1 )
{
    gln64gDPLoadTile( _SHIFTR( w1, 24,  3 ),     // tile
                 _SHIFTR( w0, 12, 12 ),     // uls
                 _SHIFTR( w0,  0, 12 ),     // ult
                 _SHIFTR( w1, 12, 12 ),     // lrs
                 _SHIFTR( w1,  0, 12 ) );   // lrt
}

static uint32_t lbw0, lbw1;
void RDP_LoadBlock( uint32_t w0, uint32_t w1 )
{
	lbw0 = w0;
	lbw1 = w1;

   gln64gDPLoadBlock( _SHIFTR( w1, 24,  3 ),    // tile
                  _SHIFTR( w0, 12, 12 ),    // uls
                  _SHIFTR( w0,  0, 12 ),    // ult
                  _SHIFTR( w1, 12, 12 ),    // lrs
                  _SHIFTR( w1,  0, 12 ) );  // dxt
}

void RDP_RepeatLastLoadBlock()
{
	RDP_LoadBlock(lbw0, lbw1);
}

void RDP_SetTileSize( uint32_t w0, uint32_t w1 )
{
   gln64gDPSetTileSize( _SHIFTR( w1, 24,  3 ),      // tile
                    _SHIFTR( w0, 12, 12 ),      // uls
                    _SHIFTR( w0,  0, 12 ),      // ult
                    _SHIFTR( w1, 12, 12 ),      // lrs
                    _SHIFTR( w1,  0, 12 ) );    // lrt
}

void RDP_LoadTLUT( uint32_t w0, uint32_t w1 )
{
    gln64gDPLoadTLUT(  _SHIFTR( w1, 24,  3 ),    // tile
                  _SHIFTR( w0, 12, 12 ),    // uls
                  _SHIFTR( w0,  0, 12 ),    // ult
                  _SHIFTR( w1, 12, 12 ),    // lrs
                  _SHIFTR( w1,  0, 12 ) );  // lrt
}

void RDP_SetOtherMode( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetOtherMode( _SHIFTR( w0, 0, 24 ),  // mode0
                     w1 );                  // mode1
    F3DEX2_WholeOtherMode( w0, w1 );
}

void RDP_SetPrimDepth( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetPrimDepth( _SHIFTR( w1, 16, 16 ),     // z
                     _SHIFTR( w1,  0, 16 ) );   // dz
}

void RDP_SetScissor( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetScissor( _SHIFTR( w1, 24, 2 ),                        // mode
                   _FIXED2FLOAT( _SHIFTR( w0, 12, 12 ), 2 ),    // ulx
                   _FIXED2FLOAT( _SHIFTR( w0,  0, 12 ), 2 ),    // uly
                   _FIXED2FLOAT( _SHIFTR( w1, 12, 12 ), 2 ),    // lrx
                   _FIXED2FLOAT( _SHIFTR( w1,  0, 12 ), 2 ) );  // lry
}

void RDP_SetConvert( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetConvert( _SHIFTR( w0, 13, 9 ),    // k0
                   _SHIFTR( w0,  4, 9 ),    // k1
                   _SHIFTL( w0,  5, 4 ) | _SHIFTR( w1, 27, 5 ), // k2
                   _SHIFTR( w1, 18, 9 ),    // k3
                   _SHIFTR( w1,  9, 9 ),    // k4
                   _SHIFTR( w1,  0, 9 ) );  // k5
}

void RDP_SetKeyR( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetKeyR( _SHIFTR( w1,  8,  8 ),      // cR
                _SHIFTR( w1,  0,  8 ),      // sR
                _SHIFTR( w1, 16, 12 ) );    // wR
}

void RDP_SetKeyGB( uint32_t w0, uint32_t w1 )
{
    gln64gDPSetKeyGB( _SHIFTR( w1, 24,  8 ),     // cG
                 _SHIFTR( w1, 16,  8 ),     // sG
                 _SHIFTR( w0, 12, 12 ),     // wG
                 _SHIFTR( w1,  8,  8 ),     // cB
                 _SHIFTR( w1,  0,  8 ),     // SB
                 _SHIFTR( w0,  0, 12 ) );   // wB
}

void RDP_FullSync( uint32_t w0, uint32_t w1 )
{
   gln64gDPFullSync();
}

void RDP_TileSync( uint32_t w0, uint32_t w1 )
{
   gln64gDPTileSync();
}

void RDP_PipeSync( uint32_t w0, uint32_t w1 )
{
   gln64gDPPipeSync();
}

void RDP_LoadSync( uint32_t w0, uint32_t w1 )
{
   gln64gDPLoadSync();
}


static void _getTexRectParams(uint32_t *w2, uint32_t *w3)
{
   unsigned texRectMode;
   uint32_t cmd1, cmd2;

   if (__RSP.bLLE)
   {
      *w2 = __RDP.w2;
      *w3 = __RDP.w3;
      return;
   }

   texRectMode = gdpTexRect;
   cmd1        = (*(uint32_t*)&gfx_info.RDRAM[__RSP.PC[__RSP.PCi] + 0]) >> 24;
   cmd2        = (*(uint32_t*)&gfx_info.RDRAM[__RSP.PC[__RSP.PCi] + 8]) >> 24;

   if (cmd1 == G_RDPHALF_1)
   {
      if (cmd2 == G_RDPHALF_2)
         texRectMode = gspTexRect;
   }
   else if (cmd1 == 0xB3)
   {
      if (cmd2 == 0xB2)
         texRectMode = gspTexRect;
      else
         texRectMode = halfTexRect;
   }
   else if (cmd1 == 0xF1)
      texRectMode = halfTexRect;

   switch (texRectMode)
   {
      case gspTexRect:
         *w2 = *(uint32_t*)&gfx_info.RDRAM[__RSP.PC[__RSP.PCi] + 4];
         __RSP.PC[__RSP.PCi] += 8;

         *w3 = *(uint32_t*)&gfx_info.RDRAM[__RSP.PC[__RSP.PCi] + 4];
         __RSP.PC[__RSP.PCi] += 8;
         break;
      case gdpTexRect:
         *w2 = *(uint32_t*)&gfx_info.RDRAM[__RSP.PC[__RSP.PCi] + 0];
         *w3 = *(uint32_t*)&gfx_info.RDRAM[__RSP.PC[__RSP.PCi] + 4];
         __RSP.PC[__RSP.PCi] += 8;
         break;
      case halfTexRect:
         *w2 = 0;
         *w3 = *(uint32_t*)&gfx_info.RDRAM[__RSP.PC[__RSP.PCi] + 4];
         __RSP.PC[__RSP.PCi] += 8;
         break;
      default:
#if 0
         assert(false && "Unknown texrect mode");
#endif
	break;
   }
}

void RDP_TexRectFlip( uint32_t w0, uint32_t w1 )
{
   uint32_t ulx, uly, lrx, lry;
	uint32_t w2, w3;
	_getTexRectParams(&w2, &w3);
	ulx = _SHIFTR(w1, 12, 12);
	uly = _SHIFTR(w1, 0, 12);
	lrx = _SHIFTR(w0, 12, 12);
	lry = _SHIFTR(w0, 0, 12);
	/* (lrx >> 2) < (ulx >> 2), with one operation fewer */
	if (lrx < (ulx & ~3u) || lry < (uly & ~3u))
		return;

	gln64gDPTextureRectangleFlip(
		_FIXED2FLOAT(ulx, 2),
		_FIXED2FLOAT(uly, 2),
		_FIXED2FLOAT(lrx, 2),
		_FIXED2FLOAT(lry, 2),
		_SHIFTR(w1, 24, 3),							// tile
		_FIXED2FLOAT((int16_t)_SHIFTR(w2, 16, 16), 5),	// s
		_FIXED2FLOAT((int16_t)_SHIFTR(w2, 0, 16), 5),	// t
		_FIXED2FLOAT((int16_t)_SHIFTR(w3, 16, 16), 10),	// dsdx
		_FIXED2FLOAT((int16_t)_SHIFTR(w3, 0, 16), 10));	// dsdy
}

void RDP_TexRect( uint32_t w0, uint32_t w1 )
{
   uint32_t ulx, uly, lrx, lry;
	uint32_t w2, w3;
	_getTexRectParams(&w2, &w3);
	ulx = _SHIFTR(w1, 12, 12);
	uly = _SHIFTR(w1,  0, 12);
	lrx = _SHIFTR(w0, 12, 12);
	lry = _SHIFTR(w0,  0, 12);
	/* (lrx >> 2) < (ulx >> 2), with one operation fewer */
	if (lrx < (ulx & ~3u) || lry < (uly & ~3u))
		return;

	if (gDP.colorImage.size == G_IM_SIZ_8b)
		tex_rect_8(w0, w1, w2, w3);
	else
		tex_rect_draw(w0, w1, w2, w3);
}


//Low Level RDP Drawing Commands:
void RDP_TriFill(uint32_t _w0, uint32_t _w1)
{
	gln64gDPTriFill(_w0, _w1);
}

void RDP_TriTxtr(uint32_t _w0, uint32_t _w1)
{
	gln64gDPTriTxtr(_w0, _w1);
}

void RDP_TriTxtrZBuff(uint32_t w0, uint32_t w1)
{
    LOG(LOG_VERBOSE, "RSP_TRI_TXTR_ZBUFF Command\n");
}

void RDP_TriShade(uint32_t _w0, uint32_t _w1)
{
	gln64gDPTriShadeZ(_w0, _w1);
}

void RDP_TriShadeZBuff(uint32_t w0, uint32_t w1)
{
    LOG(LOG_VERBOSE, "RSP_TRI_SHADE_ZBUFF Command\n");
}

void RDP_TriShadeTxtr(uint32_t _w0, uint32_t _w1)
{
	gln64gDPTriShadeTxtr(_w0, _w1);
}

void RDP_TriFillZ( uint32_t _w0, uint32_t _w1 )
{
	gln64gDPTriFillZ(_w0, _w1);
}

void RDP_TriShadeTxtrZBuff(uint32_t _w0, uint32_t _w1)
{
	gln64gDPTriShadeTxtrZ(_w0, _w1);
}

void RDP_TriShadeZ( uint32_t _w0, uint32_t _w1 )
{
	gln64gDPTriShadeZ(_w0, _w1);
}

void RDP_TriTxtrZ( uint32_t _w0, uint32_t _w1 )
{
	gln64gDPTriTxtrZ(_w0, _w1);
}

void RDP_TriShadeTxtrZ( uint32_t _w0, uint32_t _w1 )
{
	gln64gDPTriShadeTxtrZ(_w0, _w1);
}

void RDP_Init(void)
{
   int i;
   // Initialize RDP commands to RDP_UNKNOWN
   for (i = 0xC8; i <= 0xCF; i++)
      GBI.cmd[i] = RDP_Unknown;

   // Initialize RDP commands to RDP_UNKNOWN
   for (i = 0xE4; i <= 0xFF; i++)
      GBI.cmd[i] = RDP_Unknown;

   // Set known GBI commands
   GBI.cmd[G_NOOP]             = RDP_NoOp;
   GBI.cmd[G_SETCIMG]          = RDP_SetCImg;
   GBI.cmd[G_SETZIMG]          = RDP_SetZImg;
   GBI.cmd[G_SETTIMG]          = RDP_SetTImg;
   GBI.cmd[G_SETCOMBINE]       = RDP_SetCombine;
   GBI.cmd[G_SETENVCOLOR]      = RDP_SetEnvColor;
   GBI.cmd[G_SETPRIMCOLOR]     = RDP_SetPrimColor;
   GBI.cmd[G_SETBLENDCOLOR]    = RDP_SetBlendColor;
   GBI.cmd[G_SETFOGCOLOR]      = RDP_SetFogColor;
   GBI.cmd[G_SETFILLCOLOR]     = RDP_SetFillColor;
   GBI.cmd[G_FILLRECT]         = RDP_FillRect;
   GBI.cmd[G_SETTILE]          = RDP_SetTile;
   GBI.cmd[G_LOADTILE]         = RDP_LoadTile;
   GBI.cmd[G_LOADBLOCK]        = RDP_LoadBlock;
   GBI.cmd[G_SETTILESIZE]      = RDP_SetTileSize;
   GBI.cmd[G_LOADTLUT]         = RDP_LoadTLUT;
   GBI.cmd[G_RDPSETOTHERMODE]  = RDP_SetOtherMode;
   GBI.cmd[G_SETPRIMDEPTH]     = RDP_SetPrimDepth;
   GBI.cmd[G_SETSCISSOR]       = RDP_SetScissor;
   GBI.cmd[G_SETCONVERT]       = RDP_SetConvert;
   GBI.cmd[G_SETKEYR]          = RDP_SetKeyR;
   GBI.cmd[G_SETKEYGB]         = RDP_SetKeyGB;
   GBI.cmd[G_RDPFULLSYNC]      = RDP_FullSync;
   GBI.cmd[G_RDPTILESYNC]      = RDP_TileSync;
   GBI.cmd[G_RDPPIPESYNC]      = RDP_PipeSync;
   GBI.cmd[G_RDPLOADSYNC]      = RDP_LoadSync;
   GBI.cmd[G_TEXRECTFLIP]      = RDP_TexRectFlip;
   GBI.cmd[G_TEXRECT]          = RDP_TexRect;

   RDP_ResetList();
}

static
GBIFunc LLEcmd[64] = {
	/* 0x00 */
	RDP_NoOp,			RDP_Unknown,		RDP_Unknown,		RDP_Unknown,
	RDP_Unknown,		RDP_Unknown,		RDP_Unknown,		RDP_Unknown,
	RDP_TriFill,		RDP_TriFillZ,		RDP_TriTxtr,		RDP_TriTxtrZ,
	RDP_TriShade,		RDP_TriShadeZ,		RDP_TriShadeTxtr,	RDP_TriShadeTxtrZ,
	/* 0x10 */
	RDP_Unknown,		RDP_Unknown,		RDP_Unknown,		RDP_Unknown,
	RDP_Unknown,		RDP_Unknown,		RDP_Unknown,		RDP_Unknown,
	RDP_Unknown,		RDP_Unknown,		RDP_Unknown,		RDP_Unknown,
	RDP_Unknown,		RDP_Unknown,		RDP_Unknown,		RDP_Unknown,
	/* 0x20 */
	RDP_Unknown,		RDP_Unknown,		RDP_Unknown,		RDP_Unknown,
	RDP_TexRect,		RDP_TexRectFlip,	RDP_LoadSync,		RDP_PipeSync,
	RDP_TileSync,		RDP_FullSync,		RDP_SetKeyGB,		RDP_SetKeyR,
	RDP_SetConvert,		RDP_SetScissor,		RDP_SetPrimDepth,	RDP_SetOtherMode,
	/* 0x30 */
	RDP_LoadTLUT,		RDP_Unknown,		RDP_SetTileSize,	RDP_LoadBlock,
	RDP_LoadTile,		RDP_SetTile,		RDP_FillRect,		RDP_SetFillColor,
	RDP_SetFogColor,	RDP_SetBlendColor,	RDP_SetPrimColor,	RDP_SetEnvColor,
	RDP_SetCombine,		RDP_SetTImg,		RDP_SetZImg,		RDP_SetCImg
};

void RDP_Half_1( uint32_t _c )
{
   if (RDP_Half1(_c))
      LLEcmd[__RSP.cmd](__RSP.w0, __RSP.w1);
}

void gln64ProcessRDPList(void)
{
   VI_UpdateSize();
   OGL_UpdateScale();
   /* the other modes alone say whether an RDP triangle is tested */
   if (!(gSP.geometryMode & G_ZBUFFER))
   {
      gSP.geometryMode |= G_ZBUFFER;
      gDP.changed      |= CHANGED_RENDERMODE;
   }

   if (RDP_ProcessList(LLEcmd))
      gSP.changed |= CHANGED_COLORBUFFER;
}
