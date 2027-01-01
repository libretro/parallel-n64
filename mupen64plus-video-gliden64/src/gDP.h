#ifndef GDP_H
#define GDP_H

#include <boolean.h>
#include "Types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CHANGED_RENDERMODE		0x001U
#define CHANGED_CYCLETYPE		0x002U
#define CHANGED_SCISSOR			0x004U
#define CHANGED_TMEM			0x008U
#define CHANGED_TILE			0x010U
#define CHANGED_REJECT_BOX		0x020U
/*#define CHANGED_COMBINE_COLORS	0x020 */
#define CHANGED_COMBINE			0x040U
#define CHANGED_ALPHACOMPARE	0x080U
#define CHANGED_FOGCOLOR		0x100U
#define CHANGED_BLENDCOLOR		0x200U
#define CHANGED_FB_TEXTURE		0x400U
#define CHANGED_COLORBUFFER		0x1000U
#define CHANGED_CPU_FB_WRITE	0x2000U

#define TEXTUREMODE_NORMAL			0
#define TEXTUREMODE_BGIMAGE			2
#define TEXTUREMODE_FRAMEBUFFER		3
#define TEXTUREMODE_FRAMEBUFFER_BG	4

#define LOADTYPE_BLOCK			0
#define LOADTYPE_TILE			1

typedef union gDPCombine gDPCombine;
union gDPCombine
{
		GLI_ANON struct
		{
			/* muxs1 */
			unsigned	aA1		: 3;
			unsigned	sbA1	: 3;
			unsigned	aRGB1	: 3;
			unsigned	aA0		: 3;
			unsigned	sbA0	: 3;
			unsigned	aRGB0	: 3;
			unsigned	mA1		: 3;
			unsigned	saA1	: 3;
			unsigned	sbRGB1	: 4;
			unsigned	sbRGB0	: 4;

			/* muxs0 */
			unsigned	mRGB1	: 5;
			unsigned	saRGB1	: 4;
			unsigned	mA0		: 3;
			unsigned	saA0	: 3;
			unsigned	mRGB0	: 5;
			unsigned	saRGB0	: 4;
		};

		GLI_ANON struct
		{
			u32			muxs1, muxs0;
		};

		u64				mux;
};

struct FrameBuffer;
typedef struct gDPTile gDPTile;
struct gDPTile
{
	u32 format, size, line, tmem, palette;

	GLI_ANON union
	{
		GLI_ANON struct
		{
			unsigned	mirrort	: 1;
			unsigned	clampt	: 1;
			unsigned	pad0	: 30;

			unsigned	mirrors	: 1;
			unsigned	clamps	: 1;
			unsigned	pad1	: 30;
		};

		GLI_ANON struct
		{
			u32 cmt, cms;
		};
	};

	u32 maskt, masks;
	u32 originalMaskT, originalMaskS;
	u32 shiftt, shifts;
	f32 fuls, fult, flrs, flrt;
	u32 uls, ult, lrs, lrt;

	u32 textureMode;
	u32 loadType;
	u16 loadWidth;
	u16 loadHeight;
	u32 imageAddress;
	u32 frameBufferAddress;
};

typedef struct gDPLoadTileInfo gDPLoadTileInfo;
struct gDPLoadTileInfo {
	u8 size;
	u8 loadType;
	u16 uls;
	u16 ult;
	u16 lrs;
	u16 lrt;
	u16 width;
	u16 height;
	u16 texWidth;
	u32 texAddress;
	u32 dxt;
	u32 bytes;
};

typedef struct gDPScissor gDPScissor;
struct gDPScissor
{
	u32 mode;
	f32 ulx, uly, lrx, lry;
	s16 xh, yh, xl, yl;
};

typedef struct gDPInfo gDPInfo;
struct gDPInfo
{
	union OtherMode
	{
			GLI_ANON struct
			{
				unsigned int alphaCompare : 2;
				unsigned int depthSource : 1;

/*				struct */
/*				{ */
					unsigned int AAEnable : 1;
					unsigned int depthCompare : 1;
					unsigned int depthUpdate : 1;
					unsigned int imageRead : 1;
					unsigned int colorOnCvg : 1;

					unsigned int cvgDest : 2;
					unsigned int depthMode : 2;

					unsigned int cvgXAlpha : 1;
					unsigned int alphaCvgSel : 1;
					unsigned int forceBlender : 1;
					unsigned int textureEdge : 1;
/*				} renderMode; */

/*				struct */
/*				{ */
					unsigned int c2_m2b : 2;
					unsigned int c1_m2b : 2;
					unsigned int c2_m2a : 2;
					unsigned int c1_m2a : 2;
					unsigned int c2_m1b : 2;
					unsigned int c1_m1b : 2;
					unsigned int c2_m1a : 2;
					unsigned int c1_m1a : 2;
/*				} blender; */

				unsigned int blendMask : 4;
				unsigned int alphaDither : 2;
				unsigned int colorDither : 2;

				unsigned int combineKey : 1;
/*				unsigned int textureConvert : 3; */
				unsigned int convert_one : 1;
				unsigned int bi_lerp1 : 1;
				unsigned int bi_lerp0 : 1;

				unsigned int textureFilter : 2;
				unsigned int textureLUT : 2;

				unsigned int textureLOD : 1;
				unsigned int textureDetail : 2;
				unsigned int texturePersp : 1;
				unsigned int cycleType : 2;
				unsigned int unusedColorDither : 1; /* unsupported */
				unsigned int pipelineMode : 1;

				unsigned int pad : 8;

			};

			u64			_u64;

			GLI_ANON struct
			{
				u32			l, h;
			};
	} otherMode;

	gDPCombine combine;

	gDPTile tiles[8], *loadTile;
	u32 loadTileIdx;

	struct Color
	{
#ifdef __cplusplus
		Color() : r(0), g(0), b(0), a(0) {}
#endif
		f32 r, g, b, a;
	} fogColor,  blendColor, envColor, rectColor;

	struct FillColor
	{
		f32 z, dz;
		u32 color;
	} fillColor;

#ifdef __cplusplus
	struct PrimColor : public Color
	{
		f32 l, m;
	} primColor;
#else
	struct PrimColor
	{
		f32 r, g, b, a;
		f32 l, m;
	} primColor;
#endif

	struct
	{
		f32 z, deltaZ;
	} primDepth;

	struct
	{
		u32 format, size, width, bpl;
		u32 address;
	} textureImage;

	struct
	{
		u32 format, size, width, height, bpl;
		u32 address, changed;
	} colorImage;

	u32	depthImageAddress;

	gDPScissor scissor;

	struct
	{
		s32 k0, k1, k2, k3, k4, k5;
	} convert;

	struct
	{
		struct Color center, scale, width;
	} key;

	u32 changed;

	u16 TexFilterPalette[512];
	u64 paletteCRC16[16];
	u64 paletteCRC256;
	u32 half_1, half_2;

	 gDPLoadTileInfo loadInfo[512];
};

/* The other renderers have a gDP of their own, laid out differently: under
 * -fcommon the two names would be one object. */
#define gDP gli_gDP
extern gDPInfo gDP;

/* The palette's kind, G_TT_RGBA16 or G_TT_IA16; none where the mode has a kind
 * and does not turn the palette on */
/* a copy has 16 bits as they are, the palette's too */
#define GDP_COPIED (gDP.otherMode.cycleType == G_CYC_COPY)
#define GDP_TEXTURE_LUT (gDP.otherMode.textureLUT <= 1 ? G_TT_NONE : GDP_COPIED ? G_TT_RGBA16 : gDP.otherMode.textureLUT)
/* what texels of _size and _format are read as: copied, any 16 bits but YUV's
 * are the frame buffer's, of RGBA */
#define GDP_TEXEL_FORMAT(_size, _format) (GDP_COPIED && (_size) == G_IM_SIZ_16b && (_format) != G_IM_FMT_YUV && \
	GDP_TEXTURE_LUT == G_TT_NONE ? G_IM_FMT_RGBA : (_format))
/* the modes above that a texture is read by */
#define GDP_TEXTURE_MODES (GDP_TEXTURE_LUT | (GDP_COPIED ? 4 : 0))
/* the kind a background of CI goes by */
#define GDP_BG_LUT (GDP_TEXTURE_LUT == G_TT_IA16 ? G_TT_IA16 : G_TT_RGBA16)

void gli_gDPSetOtherMode( u32 mode0, u32 mode1 );
/* where clip space has the primitive's depth, and a rectangle's: that, or the nearest */
f32 gli_prim_depth_clip(void);
f32 gli_rect_depth_clip(void);
/* and the latter in the depth buffer */
f32 gli_rect_depth_buffer(void);
void gli_gDPSetPrimDepth( u16 z, u16 dz );
void gli_gDPSetTexturePersp( u32 enable );
void gli_gDPSetTextureLUT( u32 mode );
void gli_gDPSetCombine( s32 muxs0, s32 muxs1 );
void gli_gDPSetColorImage( u32 format, u32 size, u32 width, u32 address );
void gli_gDPSetTextureImage( u32 format, u32 size, u32 width, u32 address );
void gli_gDPSetDepthImage( u32 address );
void gli_gDPSetEnvColor( u32 r, u32 g, u32 b, u32 a );
void gli_gDPSetBlendColor( u32 r, u32 g, u32 b, u32 a );
void gli_gDPSetFogColor( u32 r, u32 g, u32 b, u32 a );
void gli_gDPSetFillColor( u32 c );
void gli_gDPGetFillColor(f32 _fillColor[4]);
void gli_gDPSetPrimColor( u32 m, u32 l, u32 r, u32 g, u32 b, u32 a );
void gli_gDPSetTile( u32 format, u32 size, u32 line, u32 tmem, u32 tile, u32 palette, u32 cmt, u32 cms, u32 maskt, u32 masks, u32 shiftt, u32 shifts );
void gli_gDPSetTileSize( u32 tile, u32 uls, u32 ult, u32 lrs, u32 lrt );
void gli_gDPLoadTile( u32 tile, u32 uls, u32 ult, u32 lrs, u32 lrt );
void gli_gDPLoadBlock( u32 tile, u32 uls, u32 ult, u32 lrs, u32 dxt );
/* gDP.paletteCRC16 and gDP.paletteCRC256 of the palettes as TMEM has them: before
 * either is used */
void gli_palettes_hash(void);
void gli_gDPLoadTLUT( u32 tile, u32 uls, u32 ult, u32 lrs, u32 lrt );
void gli_gDPSetScissor( u32 mode, s16 xh, s16 yh, s16 xl, s16 yl);
void gli_gDPFillRectangle( s32 ulx, s32 uly, s32 lrx, s32 lry );
void gli_gDPSetConvert( s32 k0, s32 k1, s32 k2, s32 k3, s32 k4, s32 k5 );
void gli_gDPSetKeyR( u32 cR, u32 sR, u32 wR );
void gli_gDPSetKeyGB(u32 cG, u32 sG, u32 wG, u32 cB, u32 sB, u32 wB );
/* @s and @t are s16 values and @flip a bool, passed widened */
void gli_gDPTextureRectangle( f32 ulx, f32 uly, f32 lrx, f32 lry, s32 tile, s32 s, s32 t, f32 dsdx, f32 dtdy, int flip );
void gli_gDPFullSync(void);
void gli_gDPTileSync(void);
void gli_gDPPipeSync(void);
void gli_gDPLoadSync(void);
void gli_gDPNoOp(void);

void gli_gDPLLETriangle(const u32 * _cmd);

bool gli_isCurrentColorImageDepthImage(void);
bool gli_isDepthCompareEnabled(void);
/* Does coverage times alpha cut pixels out? Only where the coverage is looked
 * at: antialiasing, or over the memory's color, as the alpha a pixel is
 * blended by or where one short of full coverage keeps that color. */
#define GLI_CVG_ALPHA_CUTS() (gDP.otherMode.cvgXAlpha != 0 && (gDP.otherMode.AAEnable != 0 || \
	((gDP.otherMode.cycleType == G_CYC_2CYCLE ? gDP.otherMode.c2_m2a : gDP.otherMode.c1_m2a) == 1 && \
	(gDP.otherMode.colorOnCvg != 0 || (gDP.otherMode.alphaCvgSel != 0 && gDP.otherMode.forceBlender != 0 && \
	(gDP.otherMode.cycleType == G_CYC_2CYCLE ? gDP.otherMode.c2_m1b : gDP.otherMode.c1_m1b) == 0)))))
/* Is the pixel blended by that alpha? One of its eight samples left is enough
 * for the RDP to draw it. Where it is not blended the VI softens what is short
 * of all eight; here, where nothing does, an edge is where half of it is. */
#define GLI_CVG_ALPHA_BLENDS() (gDP.otherMode.forceBlender != 0 && \
	(gDP.otherMode.cycleType == G_CYC_2CYCLE ? gDP.otherMode.c2_m2a == 1 && gDP.otherMode.c2_m1b == 0 : \
	gDP.otherMode.c1_m2a == 1 && gDP.otherMode.c1_m1b == 0))

#ifdef __cplusplus
}
#endif

#endif
