/*
Copyright (C) 2003 Rice1964

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
/* Rice's vertex pipeline: the vertices transformed, lit, clipped and
 * fogged as the ucodes load them, the triangles' vertices readied for
 * drawing, and the RSP and RDP state these work from. C89. */

#include <stdint.h>
#include <math.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "osal_preproc.h"
#include "float.h"
#include "Config.h"
#include "FrameBuffer.h"
#include "RenderBase.h"
#include "RiceCombiner.h"
#include "RiceRender.h"
#include "Timing.h"

#include "../../Graphics/GBI.h"
#include "../../Graphics/RDP/gDP_state.h"
#include "../../Graphics/RSP/rsp_othermode.h"
#include "../../Graphics/RSP/rsp_clip.h"
#include "../../Graphics/RSP/rsp_normals.h"

#ifdef _MSC_VER
#define noinline __declspec(noinline)
#else
#define noinline __attribute__((noinline))
#endif

/*
 *  Global variables
 */
RICE_ALIGN(16,RSP_Options gRSP);
RICE_ALIGN(16,RDP_Options gRDP);

RICE_ALIGN(16,XVECTOR4 g_normal);

RICE_ALIGN(16,XVECTOR4 g_vtxNonTransformed[MAX_VERTS]);
RICE_ALIGN(16,XVECTOR4 g_vecProjected[MAX_VERTS]);
RICE_ALIGN(16,XVECTOR4 g_vtxTransformed[MAX_VERTS]);

float       g_vtxProjected5[1000][5];
float       g_vtxProjected5Clipped[2000][5];

VECTOR2     g_fVtxTxtCoords[MAX_VERTS];
uint32_t      g_dwVtxDifColor[MAX_VERTS];
uint32_t      g_clipFlag2[MAX_VERTS];
RenderTexture g_textures[MAX_TEXTURES];
float       g_fVtxFog[MAX_VERTS];

TLITVERTEX          g_vtxBuffer[1000];
TLITVERTEX          g_clippedVtxBuffer[2000];
uint8_t               g_oglVtxColors[1000][4];
int                 g_clippedVtxCount=0;
TLITVERTEX          g_texRectTVtx[4];
unsigned short      g_vtxIndex[1000];

Light   gRSPlights[16];

RICE_ALIGN(16,Matrix  gRSPworldProject);
RICE_ALIGN(16,Matrix  gRSPmodelViewTop);

N64Light        gRSPn64lights[16];

/* the hacks' mirrors, x and y or y alone */
XMATRIX reverseXY = { { { -1,0,0,0, 0,-1,0,0, 0,0,1,0, 0,0,0,1 } } };
XMATRIX reverseY  = { { {  1,0,0,0, 0,-1,0,0, 0,0,1,0, 0,0,0,1 } } };

bool bHalfTxtScale=false;

/* ConvertImage.c's: the other mode's texture LUT bits, 14..15 */
uint32_t RiceRDP_TextTlut(void) { return gRDP.otherMode.text_tlut; }

/* vec, its w left alone, times m's upper 3x3, then normalized; the zero
   vector stays zero */
void RSP_Vtx_Clipping(int i)
{
    g_clipFlag2[i] = 0;
    if( g_vecProjected[i].w > 0 )
    {
        if( g_vecProjected[i].x > 1 )   g_clipFlag2[i] |= X_CLIP_MAX;
        if( g_vecProjected[i].x < -1 )  g_clipFlag2[i] |= X_CLIP_MIN;
        if( g_vecProjected[i].y > 1 )   g_clipFlag2[i] |= Y_CLIP_MAX;
        if( g_vecProjected[i].y < -1 )  g_clipFlag2[i] |= Y_CLIP_MIN;
    }
}

bool RSP_VerticesFit(uint32_t addr, uint32_t v0, uint32_t n, uint32_t size)
{
    return v0 < MAX_VERTS && n <= MAX_VERTS - v0 && addr <= g_dwRamSize && n * size <= g_dwRamSize - addr;
}

bool RSP_VerticesOutside(uint32_t first, uint32_t last)
{
    uint32_t i;
    bool left = true, right = true, below = true, above = true, behind = true;

    if (last < first || last >= MAX_VERTS)
        return false;
    for (i = first; i <= last && (left || right || below || above || behind); i++)
    {
        const XVECTOR4 *v = &g_vtxTransformed[i];
        left   = left && v->x < -v->w;
        right  = right && v->x > v->w;
        below  = below && v->y < -v->w;
        above  = above && v->y > v->w;
        behind = behind && v->w <= 0.0f;
    }
    return left || right || below || above || behind;
}

/* where S and T point, as gSPLookAt() loads them, and they and the lights for
 * the normals as they are (rsp_normals.h) */
static float g_lookat[2][3];
static float g_lookatVectors[2][3];
static float g_lightVectors[16][3];
static const Matrix *g_lightMatrix = &gRSPmodelViewTop;

void InitRenderBase(void)
{
    static const float lookat[2][3] = { RSP_LOOKAT_S, RSP_LOOKAT_T };
    int i;

    memcpy(g_lookat, lookat, sizeof(g_lookat));
    SetFogFactor(0, 0);
    windowSetting.fMultX = windowSetting.fMultY = 2.0f;
    windowSetting.vpLeftW = windowSetting.vpTopW = 0;
    windowSetting.vpRightW = windowSetting.vpWidthW = 640;
    windowSetting.vpBottomW = windowSetting.vpHeightW = 480;
    gRSP.maxZ = 0;
    gRSP.nVPLeftN = gRSP.nVPTopN = 0;
    gRSP.nVPRightN = 640;
    gRSP.nVPBottomN = 640;
    gRSP.nVPWidthN = 640;
    gRSP.nVPHeightN = 640;
    gRDP.scissor.left=gRDP.scissor.top=0;
    gRDP.scissor.right=gRDP.scissor.bottom=640;

    gRSP.bLightingEnable = gRSP.bTextureGen = false;
    gSP.numLights = 0;
    gRSP.curTile=gRSP.ambientLightColor=gRSP.ambientLightIndex= 0;
    gRSP.fAmbientLightR=gRSP.fAmbientLightG=gRSP.fAmbientLightB=0;
    gRSP.projectionMtxTop = gRSP.modelViewMtxTop = 0;
    gRDP.fogColor = gRDP.primitiveColor = gRDP.envColor = gRDP.primitiveDepth = gRDP.primLODMin = gRDP.primLODFrac = gRDP.LODFrac = 0;
    gRDP.fPrimitiveDepth = 0;
    gRSP.numVertices = 0;
    gRSP.maxVertexID = 0;
    gRSP.bCullFront=false;
    gRSP.bCullBack=true;
    gRSP.bFogEnabled=false;
    gRSP.bZBufferEnabled=true;
    gRSP.shadeMode=SHADE_SMOOTH;
    gRDP.keyR=gRDP.keyG=gRDP.keyB=gRDP.keyA=gRDP.keyRGB=gRDP.keyRGBA = 0;
    gRDP.fKeyA = 0;
    gRSP.DKRCMatrixIndex = gRSP.dwDKRVtxAddr = gRSP.dwDKRMatrixAddr = 0;
    gRSP.DKRBillBoard = false;

    gRSP.fTexScaleX = 1/32.0f;
    gRSP.fTexScaleY = 1/32.0f;
    gRSP.bTextureEnabled = false;

    gRSP.clip_ratio_left = 0;
    gRSP.clip_ratio_top = 0;
    gRSP.clip_ratio_right = 640;
    gRSP.clip_ratio_bottom = 480;
    gRSP.clip_ratio_negx = 1;
    gRSP.clip_ratio_negy = 1;
    gRSP.clip_ratio_posx = 1;
    gRSP.clip_ratio_posy = 1;
    gRSP.real_clip_scissor_left = 0;
    gRSP.real_clip_scissor_top = 0;
    gRSP.real_clip_scissor_right = 640;
    gRSP.real_clip_scissor_bottom = 480;
    windowSetting.clipping.left = 0;
    windowSetting.clipping.top = 0;
    windowSetting.clipping.right = 640;
    windowSetting.clipping.bottom = 480;
    windowSetting.clipping.width = 640;
    windowSetting.clipping.height = 480;
    windowSetting.clipping.needToClip = false;
    gRSP.real_clip_ratio_negx = 1;
    gRSP.real_clip_ratio_negy = 1;
    gRSP.real_clip_ratio_posx = 1;
    gRSP.real_clip_ratio_posy = 1;

    gRSP.DKRCMatrixIndex=0;
    gRSP.DKRVtxCount=0;
    gRSP.DKRBillBoard = false;
    gRSP.dwDKRVtxAddr=0;
    gRSP.dwDKRMatrixAddr=0;


    gSP.geometryMode    = 0;
    gRSP.bGeometryGBI2  = false;
    gRSP.flatVertex     = 0;
    gRSP.clipRatio      = 1;
    gDP.otherMode.l     = 0;
    gDP.otherMode.h     = RSP_OTHERMODE_FIRST_H;
    gRDP.fillColor      = 0xFFFFFFFF;
    gRDP.originalFillColor  =0;

    gRSP.ucode      = 1;
    gRSP.vertexMult = 10;
    gRSP.noNear     = false;
    gRSP.branchByW  = 0;
    gRSP.fViewScaleZ = gRSP.fViewTransZ = 511.0f;
    gRSP.bCullsAsF3D = false;

    gRDP.texturesAreReloaded = false;
    gRDP.textureIsChanged = false;
    gRDP.colorsAreReloaded = false;

    memset(&gRDP.otherMode,0,sizeof(RDP_OtherMode));
    gRDP.otherMode._u32[1] = RSP_OTHERMODE_FIRST_H;
    memset(&gRDP.tilesinfo,0,sizeof(TileAdditionalInfo)*8);
    memset(&gDP.tiles,0,sizeof(struct gDPTile)*8);

    for (i=0; i<MAX_VERTS; i++)
    {
        g_vtxNonTransformed[i].w = 1;
    }

    memset(gRSPn64lights, 0, sizeof(N64Light)*16);
}

void SetFogFactor(int16_t mul, int16_t offset)
{
    gRSP.fFogMul    = mul;
    gRSP.fFogOffset = offset;
}

void InitVertexTextureConstants(void)
{
    RenderTexture *tex0 = &g_textures[gRSP.curTile];
    TileAdditionalInfo *tile0 = &gRDP.tilesinfo[gRSP.curTile];

    float scaleX = gRSP.fTexScaleX;
    float scaleY = gRSP.fTexScaleY;

    gRSP.tex0scaleX = scaleX * tile0->fShiftScaleS/tex0->m_fTexWidth;
    gRSP.tex0scaleY = scaleY * tile0->fShiftScaleT/tex0->m_fTexHeight;

    gRSP.tex0OffsetX = tile0->fhilite_sl/tex0->m_fTexWidth;
    gRSP.tex0OffsetY = tile0->fhilite_tl/tex0->m_fTexHeight;

    if( rice_combiner.tex1Enabled )
    {
        RenderTexture *tex1 = &g_textures[(gRSP.curTile+1)&7];
        TileAdditionalInfo *tile1 = &gRDP.tilesinfo[(gRSP.curTile+1)&7];

        gRSP.tex1scaleX = scaleX * tile1->fShiftScaleS/tex1->m_fTexWidth;
        gRSP.tex1scaleY = scaleY * tile1->fShiftScaleT/tex1->m_fTexHeight;

        gRSP.tex1OffsetX = tile1->fhilite_sl/tex1->m_fTexWidth;
        gRSP.tex1OffsetY = tile1->fhilite_tl/tex1->m_fTexHeight;
    }

    gRSP.texGenXRatio = tile0->fShiftScaleS;
    gRSP.texGenYRatio = gRSP.fTexScaleX/gRSP.fTexScaleY*tex0->m_fTexWidth/tex0->m_fTexHeight*tile0->fShiftScaleT;
}

void SetLookAt(uint32_t which, float x, float y, float z)
{
    g_lookat[which][0] = x;
    g_lookat[which][1] = y;
    g_lookat[which][2] = z;
}

void LightVectors(const Matrix *m)
{
    unsigned int l;

    g_lightMatrix = m;
    for (l = 0; l < gSP.numLights && l < 16; l++)
        rsp_direction(g_lightVectors[l], &gRSPlights[l].x, m->m);
    for (l = 0; l < 2; l++)
        rsp_direction(g_lookatVectors[l], g_lookat[l], m->m);
}

static float along(const float *direction)
{
    return g_normal.x*direction[0] + g_normal.y*direction[1] + g_normal.z*direction[2];
}

void TexGen(float *s, float *t)
{
    const int linear = (gSP.geometryMode & G_TEXTURE_GEN_LINEAR) != 0;

    *s = rsp_texgen(along(g_lookatVectors[0]), linear);
    *t = rsp_texgen(along(g_lookatVectors[1]), linear);
}

static void ComputeLOD(void)
{
    TLITVERTEX *v0 = &g_vtxBuffer[0];
    TLITVERTEX *v1 = &g_vtxBuffer[1];
    RenderTexture *tex0 = &g_textures[gRSP.curTile];

    float d,dt;
    float s0, t0, s1, t1, lod, frac;
    float x = g_vtxProjected5[0][0] / g_vtxProjected5[0][3] - g_vtxProjected5[1][0] / g_vtxProjected5[1][3];
    float y = g_vtxProjected5[0][1] / g_vtxProjected5[0][3] - g_vtxProjected5[1][1] / g_vtxProjected5[1][3];

    x = windowSetting.vpWidthW*x/windowSetting.fMultX/2;
    y = windowSetting.vpHeightW*y/windowSetting.fMultY/2;
    d = sqrtf(x*x+y*y);

    s0 = v0->tcord[0].u * tex0->m_fTexWidth;
    t0 = v0->tcord[0].v * tex0->m_fTexHeight;
    s1 = v1->tcord[0].u * tex0->m_fTexWidth;
    t1 = v1->tcord[0].v * tex0->m_fTexHeight;

    dt = sqrtf((s0-s1)*(s0-s1)+(t0-t1)*(t0-t1));

    lod = dt/d;
    frac = log10f(lod)/log10f(2.0f);
    frac = (lod / powf(2.0f,floorf(frac)));
    frac = frac - floorf(frac);
    gRDP.LODFrac = (uint32_t)(frac*255);
    RiceRender_SetCombinerAndBlender();
}

/* the vertices' texture coordinates are set out of line, and given to
   them as scalars: inlined, or computed into a pair, the compiler pairs
   their divisions into approximate reciprocals, which round otherwise
   than the divisions do */

/* src moved onto the part of the render texture or back buffer that
   tile's texture was loaded from */
static noinline void rb_buffer_uv(TexCord *dst, const TexCord *src, int tile,
      TxtrCacheEntry *pEntry)
{
    RenderTexture *txtr = &g_textures[tile];
    RenderTextureInfo *info = &gRenderTextureInfos[pEntry->txtrBufIdx-1];
    float s = src->u;
    float t = src->v;

    uint32_t addrOffset = g_TI.dwAddr-info->CI_Info.dwAddr;
    uint32_t extraTop = (addrOffset>>(info->CI_Info.dwSize-1)) /info->CI_Info.dwWidth;
    uint32_t extraLeft = (addrOffset>>(info->CI_Info.dwSize-1))%info->CI_Info.dwWidth;

    s += (extraLeft+pEntry->ti.LeftToLoad)/txtr->m_fTexWidth;
    t += (extraTop+pEntry->ti.TopToLoad)/txtr->m_fTexHeight;

    s *= info->scaleX;
    t *= info->scaleY;

    dst->u = s;
    dst->v = t;
}

noinline void RiceRender_SetVertexUV(TLITVERTEX *v, const TexCord *fTex0)
{
    RenderTexture *txtr = &g_textures[0];
    if( txtr->pTextureEntry && txtr->pTextureEntry->txtrBufIdx > 0 )
        rb_buffer_uv(&v->tcord[0], fTex0, 0, txtr->pTextureEntry);
    else
        v->tcord[0] = *fTex0;
}

noinline void RiceRender_SetVertexUV2(TLITVERTEX *v, const TexCord *fTex0_, const TexCord *fTex1_)
{
    TexCord fTex0 = *fTex0_;
    TexCord fTex1 = *fTex1_;
    RenderTexture *txtr0 = &g_textures[0];
    RenderTexture *txtr1 = &g_textures[1];

    if( (options.enableHackForGames == HACK_FOR_ZELDA||options.enableHackForGames == HACK_FOR_ZELDA_MM) && rice_render.mux == UINT64_C(0x00262a60150c937f) && gRSP.curTile == 0 )
    {
        /* Hack for Zelda Sun */
        struct gDPTile *t0 = &gDP.tiles[0];
        struct gDPTile *t1 = &gDP.tiles[1];
        if( t0->format == G_IM_FMT_I && t0->size == G_IM_SIZ_8b && t0->width == 64 &&
            t1->format == G_IM_FMT_I && t1->size == G_IM_SIZ_8b && t1->width == 64 &&
            t0->height == t1->height )
        {
            fTex0.u /= 2;
            fTex0.v /= 2;
            fTex1.u /= 2;
            fTex1.v /= 2;
        }
    }

    if( txtr0->pTextureEntry && txtr0->pTextureEntry->txtrBufIdx > 0 )
        rb_buffer_uv(&v->tcord[0], &fTex0, 0, txtr0->pTextureEntry);
    else
        v->tcord[0] = fTex0;

    if( txtr1->pTextureEntry && txtr1->pTextureEntry->txtrBufIdx > 0 )
        rb_buffer_uv(&v->tcord[1], &fTex1, 1, txtr1->pTextureEntry);
    else
        v->tcord[1] = fTex1;
}

noinline void RiceRender_SetVertexUVf(TLITVERTEX *v, float s0, float t0)
{
    TexCord t;
    t.u = s0;
    t.v = t0;
    RiceRender_SetVertexUV(v, &t);
}

noinline void RiceRender_SetVertexUV2f(TLITVERTEX *v, float s0, float t0, float s1, float t1)
{
    TexCord c0, c1;
    c0.u = s0;
    c0.v = t0;
    c1.u = s1;
    c1.v = t1;
    RiceRender_SetVertexUV2(v, &c0, &c1);
}

static noinline void InitVertex_scale_hack_check(uint32_t dwV)
{
    /* Check for txt scale hack */
    if( gDP.tiles[lastSetTile].size == G_IM_SIZ_32b || gDP.tiles[lastSetTile].size == G_IM_SIZ_4b )
    {
        int width = ((gDP.tiles[lastSetTile].uls  - gDP.tiles[lastSetTile].lrs+1)<<1);
        int height = ((gDP.tiles[lastSetTile].ult - gDP.tiles[lastSetTile].lrt+1)<<1);
        if( g_fVtxTxtCoords[dwV].x*gRSP.fTexScaleX == width || g_fVtxTxtCoords[dwV].y*gRSP.fTexScaleY == height )
            bHalfTxtScale=true;
    }
}

static noinline void InitVertex_notopengl_or_clipper_adjust(TLITVERTEX *v, uint32_t dwV)
{
    v->x = g_vecProjected[dwV].x*gRSP.vtxXMul+gRSP.vtxXAdd;
    v->y = g_vecProjected[dwV].y*gRSP.vtxYMul+gRSP.vtxYAdd;
    v->z = (g_vecProjected[dwV].z + 1.0f) * 0.5f;    /* DirectX minZ=0, maxZ=1 */
    v->rhw = g_vecProjected[dwV].w;
}

static noinline void InitVertex_texgen_correct(TLITVERTEX *v, uint32_t dwV)
{
    /* Correction for texGen result */
    float u0,u1,v0,v1;
    RenderTexture *tex0 = &g_textures[gRSP.curTile];
    u0 = g_fVtxTxtCoords[dwV].x * 32 * 1024 * gRSP.fTexScaleX / tex0->m_fTexWidth;
    v0 = g_fVtxTxtCoords[dwV].y * 32 * 1024 * gRSP.fTexScaleY / tex0->m_fTexHeight;
    u0 *= (gRDP.tilesinfo[gRSP.curTile].fShiftScaleS);
    v0 *= (gRDP.tilesinfo[gRSP.curTile].fShiftScaleT);
    u0 -= gRSP.tex0OffsetX;
    v0 -= gRSP.tex0OffsetY;

    if( rice_combiner.tex1Enabled )
    {
        RenderTexture *tex1 = &g_textures[(gRSP.curTile+1)&7];
        u1 = g_fVtxTxtCoords[dwV].x * 32 * 1024 * gRSP.fTexScaleX / tex1->m_fTexWidth;
        v1 = g_fVtxTxtCoords[dwV].y * 32 * 1024 * gRSP.fTexScaleY / tex1->m_fTexHeight;
        u1 *= gRDP.tilesinfo[(gRSP.curTile+1)&7].fShiftScaleS;
        v1 *= gRDP.tilesinfo[(gRSP.curTile+1)&7].fShiftScaleT;
        u1 -= gRSP.tex1OffsetX;
        v1 -= gRSP.tex1OffsetY;
        RiceRender_SetVertexUV2f(v, u0, v0, u1, v1);
    }
    else
        RiceRender_SetVertexUVf(v, u0, v0);
}

static void multiply_subtract2(float *d, const float *m1, const float *m2, const float *s)
{
    int i;
    for (i = 0; i < 2; i++)
        d[i] = m1[i] * m2[i] - s[i];
}

static void InitVertex(uint32_t dwV, uint32_t vtxIndex, bool bTexture)
{
    TLITVERTEX *v = &g_vtxBuffer[vtxIndex];
    g_vtxProjected5[vtxIndex][0] = g_vtxTransformed[dwV].x;
    g_vtxProjected5[vtxIndex][1] = g_vtxTransformed[dwV].y;
    g_vtxProjected5[vtxIndex][2] = gRDP.otherMode.depth_source
        ? (gRDP.fPrimitiveDepth * 2.0f - 1.0f) * g_vtxTransformed[dwV].w : g_vtxTransformed[dwV].z;
    g_vtxProjected5[vtxIndex][3] = g_vtxTransformed[dwV].w;
    g_vtxProjected5[vtxIndex][4] = g_fVtxFog[dwV];

    g_vtxIndex[vtxIndex] = vtxIndex;

    if( options.bOGLVertexClipper == true )
        InitVertex_notopengl_or_clipper_adjust(v, dwV);

    v->dcDiffuse = g_dwVtxDifColor[dwV];
    if( gRDP.otherMode.key_en )
    {
        v->dcDiffuse &= 0x00FFFFFF;
        v->dcDiffuse |= (gRDP.keyA<<24);
    }
    else if( gRDP.otherMode.aa_en && gRDP.otherMode.clr_on_cvg==0 )
    {
        v->dcDiffuse |= 0xFF000000;
    }

    if( options.bWinFrameMode )
        v->dcDiffuse = g_dwVtxDifColor[dwV];

    g_oglVtxColors[vtxIndex][0] = v->r;
    g_oglVtxColors[vtxIndex][1] = v->g;
    g_oglVtxColors[vtxIndex][2] = v->b;
    g_oglVtxColors[vtxIndex][3] = v->a;

    if( bTexture )
    {
        /* If the vert is already lit, then there is no normal (and hence
           we can't generate tex coord). Only scale if not generated
           automatically */
        if (gRSP.bTextureGen && gRSP.bLightingEnable)
            InitVertex_texgen_correct(v, dwV);
        else
        {
            TexCord tex0;
            multiply_subtract2(&tex0.u, &g_fVtxTxtCoords[dwV].x, &gRSP.tex0scaleX, &gRSP.tex0OffsetX);

            if( rice_combiner.tex1Enabled )
            {
                TexCord tex1;
                multiply_subtract2(&tex1.u, &g_fVtxTxtCoords[dwV].x, &gRSP.tex1scaleX, &gRSP.tex1OffsetX);

                RiceRender_SetVertexUV2(v, &tex0, &tex1);
            }
            else
                RiceRender_SetVertexUV(v, &tex0);
        }

        if(g_curRomInfo.bTextureScaleHack && !bHalfTxtScale)
            InitVertex_scale_hack_check(dwV);
    }
}

uint32_t LightVert(int vidx)
{
    float fCosT;
    /* Do ambient */
    float r = gRSP.fAmbientLightR;
    float g = gRSP.fAmbientLightG;
    float b = gRSP.fAmbientLightB;

    if( options.enableHackForGames != HACK_FOR_ZELDA_MM )
    {
        unsigned int l;
        for (l=0; l < gSP.numLights; l++)
        {
            fCosT = along(g_lightVectors[l]);

            if (fCosT > 0 )
            {
                r += gRSPlights[l].fr * fCosT;
                g += gRSPlights[l].fg * fCosT;
                b += gRSPlights[l].fb * fCosT;
            }
        }
    }
    else
    {
        XVECTOR4 v;
        unsigned int l;
        bool transformed = false;

        for (l=0; l < gSP.numLights; l++)
        {
            if( gRSPlights[l].range == 0 )
            {
                /* Regular directional light */
                fCosT = along(g_lightVectors[l]);

                if (fCosT > 0 )
                {
                    r += gRSPlights[l].fr * fCosT;
                    g += gRSPlights[l].fg * fCosT;
                    b += gRSPlights[l].fb * fCosT;
                }
            }
            else
            {
                /* Point light */
                XVECTOR3 dir;
                float towards[3];
                float d2;

                if( !transformed )
                {
                    Vec3Transform(&v, (XVECTOR3*)&g_vtxNonTransformed[vidx], &gRSPmodelViewTop);    /* Convert to w=1 */
                    transformed = true;
                }

                dir.x = gRSPlights[l].x - v.x;
                dir.y = gRSPlights[l].y - v.y;
                dir.z = gRSPlights[l].z - v.z;
                d2 = sqrtf(dir.x*dir.x+dir.y*dir.y+dir.z*dir.z);
                dir.x /= d2;
                dir.y /= d2;
                dir.z /= d2;

                rsp_direction(towards, &dir.x, g_lightMatrix->m);
                fCosT = along(towards);

                if (fCosT > 0 )
                {
                    float f = d2/15000*50;
                    f = 1 - MIN(f,1);
                    fCosT *= f*f;

                    r += gRSPlights[l].fr * fCosT;
                    g += gRSPlights[l].fg * fCosT;
                    b += gRSPlights[l].fb * fCosT;
                }
            }
        }
    }

    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    return ((0xff000000)|(((uint32_t)r)<<16)|(((uint32_t)g)<<8)|((uint32_t)b));
}

void SetVertexFog(uint32_t i, bool shaded)
{
    if( gRSP.bFogEnabled )
    {
        /* one behind the eye has none or all of it, by the side its z is of */
        const float w   = g_vtxTransformed[i].w;
        const float z   = g_vtxTransformed[i].z / (w > 1.0f / 65536.0f ? w : 1.0f / 65536.0f);
        const float fog = z * gRSP.fFogMul + gRSP.fFogOffset;
        const uint32_t a = fog > 0.0f ? fog < 255.0f ? (uint32_t)fog : 255 : 0;
        g_dwVtxDifColor[i] = (g_dwVtxDifColor[i] & 0x00FFFFFF) | (a << 24);
    }
    g_fVtxFog[i] = shaded || gRSP.bFogEnabled ? (g_dwVtxDifColor[i] >> 24) / 255.0f : 0.0f;
}

/* the dwNum vertices at dwAddr (already checked) loaded from dwV0 on:
 * transformed into g_vtxTransformed and g_vecProjected (x, y, z and 1/w),
 * lit or coloured into g_dwVtxDifColor, fogged, clipped, and their
 * texture coordinates into g_fVtxTxtCoords */
void ProcessVertexData(uint32_t dwAddr, uint32_t dwV0, uint32_t dwNum)
{
    uint8_t *rdram_u8;
    FiddledVtx * pVtxBase;
    uint32_t i;

    UpdateCombinedMatrix();

    rdram_u8 = (uint8_t*)gfx_info.RDRAM;
    pVtxBase = (FiddledVtx*)(rdram_u8 + dwAddr);
    g_pVtxBase = pVtxBase;

    if (gRSP.bLightingEnable)
        LightVectors(&gRSPmodelViewTop);
    for (i = dwV0; i < dwV0 + dwNum; i++)
    {
        FiddledVtx *vert = &pVtxBase[i - dwV0];

        SP_Timing(RSP_GBI0_Vtx);

        g_vtxNonTransformed[i].x = (float)vert->x;
        g_vtxNonTransformed[i].y = (float)vert->y;
        g_vtxNonTransformed[i].z = (float)vert->z;

        Vec3Transform(&g_vtxTransformed[i], (XVECTOR3*)&g_vtxNonTransformed[i], &gRSPworldProject); /* Convert to w=1 */

        g_vecProjected[i].w = 1.0f / g_vtxTransformed[i].w;
        g_vecProjected[i].x = g_vtxTransformed[i].x * g_vecProjected[i].w;
        g_vecProjected[i].y = g_vtxTransformed[i].y * g_vecProjected[i].w;
        g_vecProjected[i].z = g_vtxTransformed[i].z * g_vecProjected[i].w;

        RSP_Vtx_Clipping(i);

        if( gRSP.bLightingEnable )
        {
            g_normal.x = (float)vert->norma.nx;
            g_normal.y = (float)vert->norma.ny;
            g_normal.z = (float)vert->norma.nz;

            g_dwVtxDifColor[i] = LightVert(i);
            *(((uint8_t*)&(g_dwVtxDifColor[i]))+3) = vert->rgba.a; /* still use alpha from the vertex */
        }
        else
        {
            if( (gSP.geometryMode & G_SHADE) == 0 && gRSP.ucode < 5 )  /* Shade is disabled */
            {
                /* FLAT shade */
                g_dwVtxDifColor[i] = gRDP.primitiveColor;
            }
            else
            {
                uint8_t *color = (uint8_t*)&g_dwVtxDifColor[i];
                color[0] = vert->rgba.b;
                color[1] = vert->rgba.g;
                color[2] = vert->rgba.r;
                color[3] = vert->rgba.a;
            }
        }

        if( options.bWinFrameMode )
            g_dwVtxDifColor[i] = COLOR_RGBA(vert->rgba.r, vert->rgba.g, vert->rgba.b, vert->rgba.a);

        SetVertexFog(i, (gSP.geometryMode & G_SHADE) != 0);

        /* If the vertex is already lit, then there is no normal (and
           hence we can't generate tex coord) */
        if (gRSP.bTextureGen && gRSP.bLightingEnable )
            TexGen(&g_fVtxTxtCoords[i].x, &g_fVtxTxtCoords[i].y);
        else
        {
            g_fVtxTxtCoords[i].x = (float)vert->tu;
            g_fVtxTxtCoords[i].y = (float)vert->tv;
        }
    }
}

/* The triangle of the vertices at @at on, cut as the RSP cuts it: the shade is
 * taken along the screen, and a vertex behind the eye is nowhere on it. (Its
 * depths are those of the vertices @dwV: a primitive's cuts nothing.) Returns
 * the vertices it is then, of up to RSP_CLIP_CORNERS - 2 triangles. */
#define CUT_FLOATS 13
static uint32_t cut_triangle(uint32_t at, const uint32_t dwV[3])
{
   float v[3][CUT_FLOATS], corners[RSP_CLIP_CORNERS][CUT_FLOATS];
   const float *in[3];
   const TLITVERTEX first = g_vtxBuffer[at];
   uint32_t i, k, n, c, to = at;

   for (i = 0; i < 3; i++)
   {
      const TLITVERTEX *b = &g_vtxBuffer[at + i];
      float *f = v[i];
      memcpy(f, g_vtxProjected5[at + i], 5 * sizeof(float));
      f[2] = g_vtxTransformed[dwV[i]].z;
      for (c = 0; c < 4; c++)
         f[5 + c] = g_oglVtxColors[at + i][c];
      f[9]  = b->tcord[0].u; f[10] = b->tcord[0].v;
      f[11] = b->tcord[1].u; f[12] = b->tcord[1].v;
      in[i] = f;
   }
   n = rsp_clip_triangle(in, CUT_FLOATS, (float)gRSP.clipRatio, gRSP.noNear, corners[0]);

   for (i = 1; i + 1 < n; i++)
      for (k = 0; k < 3; k++, to++)
      {
         const float *f = corners[k ? i + k - 1 : 0];
         TLITVERTEX *b  = &g_vtxBuffer[to];
         *b = first;
         memcpy(g_vtxProjected5[to], f, 5 * sizeof(float));
         if (gRDP.otherMode.depth_source)
            g_vtxProjected5[to][2] = (gRDP.fPrimitiveDepth * 2.0f - 1.0f) * f[3];
         for (c = 0; c < 4; c++)
            g_oglVtxColors[to][c] = (uint8_t)(f[5 + c] + 0.5f);
         b->r = g_oglVtxColors[to][0]; b->g = g_oglVtxColors[to][1];
         b->b = g_oglVtxColors[to][2]; b->a = g_oglVtxColors[to][3];
         b->tcord[0].u = f[9];  b->tcord[0].v = f[10];
         b->tcord[1].u = f[11]; b->tcord[1].v = f[12];
         g_vtxIndex[to] = (uint16_t)to;
      }
   return to - at;
}

bool PrepareTriangle(uint32_t dwV0, uint32_t dwV1, uint32_t dwV2)
{
   const uint32_t dwV[3] = { dwV0, dwV1, dwV2 };
   const float ratio = (float)gRSP.clipRatio;
   bool textureFlag;
   const uint32_t color[3] = { g_dwVtxDifColor[dwV0], g_dwVtxDifColor[dwV1], g_dwVtxDifColor[dwV2] };
   const bool flat = gRSP.flatVertex != 0 && status.primitiveType != PRIM_DMA_TRI;

   SP_Timing(SP_Each_Triangle);

   if (flat)
   {
      /* (the alpha is each vertex's, as the RSP has it) */
      const uint32_t rgb = color[gRSP.flatVertex - 1] & 0x00FFFFFF;
      g_dwVtxDifColor[dwV0] = rgb | (color[0] & 0xFF000000);
      g_dwVtxDifColor[dwV1] = rgb | (color[1] & 0xFF000000);
      g_dwVtxDifColor[dwV2] = rgb | (color[2] & 0xFF000000);
   }

   textureFlag = (rice_combiner.tex0Enabled || rice_combiner.tex1Enabled || gRSP.ucode == 6 );

   /* room for it cut */
   if (gRSP.numVertices + 3 * (RSP_CLIP_CORNERS - 2) > sizeof(g_vtxIndex) / sizeof(g_vtxIndex[0]))
      RiceRender_DrawTriangles();

   InitVertex(dwV0, gRSP.numVertices, textureFlag);
   InitVertex(dwV1, gRSP.numVertices+1, textureFlag);
   InitVertex(dwV2, gRSP.numVertices+2, textureFlag);

   if (flat)
   {
      /* another triangle may have them too */
      g_dwVtxDifColor[dwV0] = color[0];
      g_dwVtxDifColor[dwV1] = color[1];
      g_dwVtxDifColor[dwV2] = color[2];
   }

   if(gRSP.numVertices == 0 && g_curRomInfo.bEnableTxtLOD && gRDP.otherMode.text_lod)
   {
      if( rice_combiner.tex1Enabled && DecodedMux_IsUsed(&rice_combiner.mux, MUX_LODFRAC, MUX_MASK) )
         ComputeLOD();
      else
         gRDP.LODFrac = 0;
   }

   if (rsp_clip_outside(&g_vtxTransformed[dwV0].x, ratio)
         || rsp_clip_outside(&g_vtxTransformed[dwV1].x, ratio)
         || rsp_clip_outside(&g_vtxTransformed[dwV2].x, ratio))
      gRSP.numVertices += cut_triangle(gRSP.numVertices, dwV);
   else
      gRSP.numVertices += 3;
   status.dwNumTrisRendered++;

   return true;
}

/* vertex @idx of a line, moved (@ox,@oy) in the view's -1 to 1 */
static void LineCorner(uint32_t idx, float ox, float oy, float w)
{
   g_vtxProjected5[idx][0] += ox * w;
   g_vtxProjected5[idx][1] += oy * w;
   if (options.bOGLVertexClipper == true)
   {
      g_vtxBuffer[idx].x += ox * gRSP.vtxXMul;
      g_vtxBuffer[idx].y += oy * gRSP.vtxYMul;
   }
}

/* the line from @dwV0 to @dwV1 as a quad of two triangles, @halfWidth
 * N64 pixels to each side of it, as GLideN64 draws a thick line: each
 * end keeps its depth, colour and texture coordinates. False, and
 * nothing added, when an end is behind the eye or the ends meet on
 * the screen */
bool PrepareLine(uint32_t dwV0, uint32_t dwV1, float halfWidth)
{
   const float hx = gRSP.nVPWidthN * 0.5f, hy = gRSP.nVPHeightN * 0.5f;
   const float w0 = g_vtxTransformed[dwV0].w, w1 = g_vtxTransformed[dwV1].w;
   float dx, dy, len, ox, oy;
   bool textureFlag;
   uint32_t n = gRSP.numVertices;

   if (w0 <= 0 || w1 <= 0 || hx <= 0 || hy <= 0)
      return false;

   /* the line in N64 pixels, and the step across it */
   dx = (g_vecProjected[dwV1].x - g_vecProjected[dwV0].x) * hx;
   dy = (g_vecProjected[dwV1].y - g_vecProjected[dwV0].y) * hy;
   len = sqrtf(dx*dx + dy*dy);
   if (len < 0.0001f)
      return false;
   ox = -dy * halfWidth / (len * hx);
   oy =  dx * halfWidth / (len * hy);

   textureFlag = (rice_combiner.tex0Enabled || rice_combiner.tex1Enabled || gRSP.ucode == 6 );

   /* (v0+, v0-, v1+) and (v1+, v0-, v1-) */
   InitVertex(dwV0, n,   textureFlag);
   InitVertex(dwV0, n+1, textureFlag);
   InitVertex(dwV1, n+2, textureFlag);
   InitVertex(dwV1, n+3, textureFlag);
   InitVertex(dwV0, n+4, textureFlag);
   InitVertex(dwV1, n+5, textureFlag);
   LineCorner(n,    ox,  oy, w0);
   LineCorner(n+1, -ox, -oy, w0);
   LineCorner(n+2,  ox,  oy, w1);
   LineCorner(n+3,  ox,  oy, w1);
   LineCorner(n+4, -ox, -oy, w0);
   LineCorner(n+5, -ox, -oy, w1);

   gRSP.numVertices += 6;
   status.dwNumTrisRendered += 2;

   return true;
}

/* true when the triangle may be seen: false when it is culled, or when
 * all three vertices are past the same side of the view */
bool IsTriangleVisible(uint32_t dwV0, uint32_t dwV1, uint32_t dwV2)
{
    /* the list can have any */
    if (dwV0 >= MAX_VERTS || dwV1 >= MAX_VERTS || dwV2 >= MAX_VERTS)
        return false;

    if ((gRSP.bCullFront || gRSP.bCullBack) && gRDP.otherMode.zmode != 3)
    {
        const XVECTOR4 *v0 = &g_vecProjected[dwV0];
        const XVECTOR4 *v1 = &g_vecProjected[dwV1];
        const XVECTOR4 *v2 = &g_vecProjected[dwV2];

        float V1 = v2->x - v0->x;
        float V2 = v2->y - v0->y;

        float W1 = v2->x - v1->x;
        float W2 = v2->y - v1->y;

        float fDirection = ((V1 * W2) - (V2 * W1)) * v1->w * v2->w * v0->w;

        if (fDirection < 0 && gRSP.bCullBack)
        {
           status.dwNumTrisClipped++;
           return false;
        }
        else if (fDirection > 0 && gRSP.bCullFront)
        {
           status.dwNumTrisClipped++;
           return false;
        }
    }

    if( g_clipFlag2[dwV0]&g_clipFlag2[dwV1]&g_clipFlag2[dwV2] )
        return false;

    return true;
}


void SetPrimitiveColor(uint32_t dwCol, uint32_t LODMin, uint32_t LODFrac)
{
    gRDP.colorsAreReloaded = true;
    gRDP.primitiveColor = dwCol;
    gRDP.primLODMin = LODMin;
    gRDP.primLODFrac = LODFrac;
    if( gRDP.primLODFrac < gRDP.primLODMin )
        gRDP.primLODFrac = gRDP.primLODMin;

    gRDP.fvPrimitiveColor[0] = ((dwCol>>16)&0xFF)/255.0f;  /* R */
    gRDP.fvPrimitiveColor[1] = ((dwCol>>8)&0xFF)/255.0f;   /* G */
    gRDP.fvPrimitiveColor[2] = ((dwCol)&0xFF)/255.0f;      /* B */
    gRDP.fvPrimitiveColor[3] = ((dwCol>>24)&0xFF)/255.0f;  /* A */
}

/* z=0x7FFF the farthest, z=0 the nearest; dwDZ is not used */
void SetPrimitiveDepth(uint32_t z, uint32_t dwDZ)
{
    gRDP.primitiveDepth = z & 0x7FFF;
    gRDP.fPrimitiveDepth = (float)(gRDP.primitiveDepth)/(float)0x8000;
}

void SetVertexXYZ(uint32_t vertex, float x, float y, float z)
{
    g_vecProjected[vertex].x = x;
    g_vecProjected[vertex].y = y;
    g_vecProjected[vertex].z = z;

    g_vtxTransformed[vertex].x = x*g_vtxTransformed[vertex].w;
    g_vtxTransformed[vertex].y = y*g_vtxTransformed[vertex].w;
    g_vtxTransformed[vertex].z = z*g_vtxTransformed[vertex].w;
}

/* Diddy Kong Racing's vertices: 10 bytes each, the halfwords swapped */
void ProcessVertexDataDKR(uint32_t dwAddr, uint32_t dwV0, uint32_t dwNum)
{
    uint8_t *rdram_u8;
    uintptr_t pVtxBase;
    Matrix *matWorldProject;
    bool addbase;
    int nOff = 0;
    uint32_t end = dwV0 + dwNum;
    uint32_t i;

    UpdateCombinedMatrix();

    rdram_u8 = (uint8_t*)gfx_info.RDRAM;
    pVtxBase = (uintptr_t)(rdram_u8 + dwAddr);
    g_pVtxBase = (FiddledVtx*)pVtxBase;

    matWorldProject = &gRSP.DKRMatrixes[gRSP.DKRCMatrixIndex];

    addbase = gRSP.DKRBillBoard && gRSP.DKRCMatrixIndex == 2;

    if( addbase && gRSP.DKRVtxCount == 0 && dwNum > 1 )
        gRSP.DKRVtxCount++;

    if (gRSP.bLightingEnable)
        LightVectors(matWorldProject);
    for (i = dwV0; i < end; i++)
    {
        short wA, wB;
        int8_t r, g, b, a;

        g_vtxNonTransformed[i].x = (float)*(short*)((pVtxBase+nOff + 0) ^ 2);
        g_vtxNonTransformed[i].y = (float)*(short*)((pVtxBase+nOff + 2) ^ 2);
        g_vtxNonTransformed[i].z = (float)*(short*)((pVtxBase+nOff + 4) ^ 2);

        Vec3Transform(&g_vtxTransformed[i], (XVECTOR3*)&g_vtxNonTransformed[i], matWorldProject);  /* Convert to w=1 */

        if( gRSP.DKRVtxCount == 0 && dwNum==1 )
        {
            gRSP.DKRBaseVec.x = g_vtxTransformed[i].x;
            gRSP.DKRBaseVec.y = g_vtxTransformed[i].y;
            gRSP.DKRBaseVec.z = g_vtxTransformed[i].z;
            gRSP.DKRBaseVec.w = g_vtxTransformed[i].w;
        }
        else if( addbase )
        {
            g_vtxTransformed[i].x += gRSP.DKRBaseVec.x;
            g_vtxTransformed[i].y += gRSP.DKRBaseVec.y;
            g_vtxTransformed[i].z += gRSP.DKRBaseVec.z;
            g_vtxTransformed[i].w  = gRSP.DKRBaseVec.w;
        }

        g_vecProjected[i].w = 1.0f / g_vtxTransformed[i].w;
        g_vecProjected[i].x = g_vtxTransformed[i].x * g_vecProjected[i].w;
        g_vecProjected[i].y = g_vtxTransformed[i].y * g_vecProjected[i].w;
        g_vecProjected[i].z = g_vtxTransformed[i].z * g_vecProjected[i].w;

        gRSP.DKRVtxCount++;

        RSP_Vtx_Clipping(i);

        wA = *(short*)((pVtxBase+nOff + 6) ^ 2);
        wB = *(short*)((pVtxBase+nOff + 8) ^ 2);

        r = (int8_t)(wA >> 8);
        g = (int8_t)(wA);
        b = (int8_t)(wB >> 8);
        a = (int8_t)(wB);

        if (gRSP.bLightingEnable)
        {
            g_normal.x = (int8_t)r;
            g_normal.y = (int8_t)g;
            g_normal.z = (int8_t)b;

            g_dwVtxDifColor[i] = LightVert(i);
        }
        else   /* Assign true vert colour after lighting/fogging */
            g_dwVtxDifColor[i] = COLOR_RGBA(r, g, b, a);

        /* (its microcode leaves the blender no fog without the mode) */
        SetVertexFog(i, false);

        g_fVtxTxtCoords[i].x = g_fVtxTxtCoords[i].y = 1;

        nOff += 10;
    }
}

/* Conker's Bad Fur Day's vertices: lit by the lights' colours alone, the
   texgen normals at dwConkerVtxZAddr */
void ProcessVertexDataConker(uint32_t dwAddr, uint32_t dwV0, uint32_t dwNum)
{
    uint8_t *rdram_u8;
    FiddledVtx * pVtxBase;
    uint32_t i;

    UpdateCombinedMatrix();

    rdram_u8 = (uint8_t*)gfx_info.RDRAM;
    pVtxBase = (FiddledVtx*)(rdram_u8 + dwAddr);
    g_pVtxBase = pVtxBase;

    if (gRSP.bLightingEnable)
        LightVectors(&gRSPmodelViewTop);
    for (i = dwV0; i < dwV0 + dwNum; i++)
    {
        FiddledVtx *vert = &pVtxBase[i - dwV0];

        SP_Timing(RSP_GBI0_Vtx);

        g_vtxNonTransformed[i].x = (float)vert->x;
        g_vtxNonTransformed[i].y = (float)vert->y;
        g_vtxNonTransformed[i].z = (float)vert->z;

        Vec3Transform(&g_vtxTransformed[i], (XVECTOR3*)&g_vtxNonTransformed[i], &gRSPworldProject); /* Convert to w=1 */
        g_vecProjected[i].w = 1.0f / g_vtxTransformed[i].w;
        g_vecProjected[i].x = g_vtxTransformed[i].x * g_vecProjected[i].w;
        g_vecProjected[i].y = g_vtxTransformed[i].y * g_vecProjected[i].w;
        g_vecProjected[i].z = g_vtxTransformed[i].z * g_vecProjected[i].w;

        RSP_Vtx_Clipping(i);

        if( gRSP.bLightingEnable )
        {
            uint32_t r= ((gRSP.ambientLightColor>>16)&0xFF);
            uint32_t g= ((gRSP.ambientLightColor>> 8)&0xFF);
            uint32_t b= ((gRSP.ambientLightColor    )&0xFF);
            uint32_t k;
            for( k=1; k<= gSP.numLights; k++)
            {
                r += gRSPlights[k].r;
                g += gRSPlights[k].g;
                b += gRSPlights[k].b;
            }
            if( r>255 ) r=255;
            if( g>255 ) g=255;
            if( b>255 ) b=255;
            r *= vert->rgba.r ;
            g *= vert->rgba.g ;
            b *= vert->rgba.b ;
            r >>= 8;
            g >>= 8;
            b >>= 8;
            g_dwVtxDifColor[i] = 0xFF000000;
            g_dwVtxDifColor[i] |= (r<<16);
            g_dwVtxDifColor[i] |= (g<< 8);
            g_dwVtxDifColor[i] |= (b    );

            *(((uint8_t*)&(g_dwVtxDifColor[i]))+3) = vert->rgba.a; /* still use alpha from the vertex */
        }
        else
        {
            if( (gSP.geometryMode & G_SHADE) == 0 && gRSP.ucode < 5 )  /* Shade is disabled */
                g_dwVtxDifColor[i] = gRDP.primitiveColor;
            else    /* FLAT shade */
                g_dwVtxDifColor[i] = COLOR_RGBA(vert->rgba.r, vert->rgba.g, vert->rgba.b, vert->rgba.a);
        }

        if( options.bWinFrameMode )
            g_dwVtxDifColor[i] = COLOR_RGBA(vert->rgba.r, vert->rgba.g, vert->rgba.b, vert->rgba.a);

        SetVertexFog(i, (gSP.geometryMode & G_SHADE) != 0);

        /* If the vert is already lit, then there is no normal (and hence
           we can't generate tex coord) */
        if (gRSP.bTextureGen && gRSP.bLightingEnable )
        {
            g_normal.x = (float)*(int8_t*)(rdram_u8 + (((i<<1)+0)^3)+dwConkerVtxZAddr);
            g_normal.y = (float)*(int8_t*)(rdram_u8 + (((i<<1)+1)^3)+dwConkerVtxZAddr);
            g_normal.z = (float)*(int8_t*)(rdram_u8 + (((i<<1)+2)^3)+dwConkerVtxZAddr);
            TexGen(&g_fVtxTxtCoords[i].x, &g_fVtxTxtCoords[i].y);
        }
        else
        {
            g_fVtxTxtCoords[i].x = (float)vert->tu;
            g_fVtxTxtCoords[i].y = (float)vert->tv;
        }
    }
}


typedef struct
{
    short y;
    short x;
    short flag;
    short z;
} RS_Vtx_XYZ;

typedef union
{
    struct
    {
        uint8_t a;
        uint8_t b;
        uint8_t g;
        uint8_t r;
    };

    struct
    {
        char na;    /* A */
        int8_t nz;    /* B */
        int8_t ny;    /* G */
        int8_t nx;    /* R */
    };
} RS_Vtx_Color;

/* Rogue Squadron's vertices: the positions and the colours (or normals)
   in two arrays */
void ProcessVertexData_Rogue_Squadron(uint32_t dwXYZAddr, uint32_t dwColorAddr, uint32_t dwXYZCmd, uint32_t dwColorCmd)
{
    uint8_t *rdram_u8;
    uint32_t dwV0 = 0;
    uint32_t dwNum = (dwXYZCmd&0xFF00)>>10;
    RS_Vtx_XYZ * pVtxXYZBase;
    RS_Vtx_Color * pVtxColorBase;
    uint32_t i;

    UpdateCombinedMatrix();

    rdram_u8 = (uint8_t*)gfx_info.RDRAM;
    pVtxXYZBase = (RS_Vtx_XYZ*)(rdram_u8 + dwXYZAddr);
    pVtxColorBase = (RS_Vtx_Color*)(rdram_u8 + dwColorAddr);

    if (gRSP.bLightingEnable)
        LightVectors(&gRSPmodelViewTop);
    for (i = dwV0; i < dwV0 + dwNum; i++)
    {
        const RS_Vtx_XYZ *vertxyz = &pVtxXYZBase[i - dwV0];
        const RS_Vtx_Color *vertcolors = &pVtxColorBase[i - dwV0];

        g_vtxNonTransformed[i].x = (float)vertxyz->x;
        g_vtxNonTransformed[i].y = (float)vertxyz->y;
        g_vtxNonTransformed[i].z = (float)vertxyz->z;

        Vec3Transform(&g_vtxTransformed[i], (XVECTOR3*)&g_vtxNonTransformed[i], &gRSPworldProject); /* Convert to w=1 */
        g_vecProjected[i].w = 1.0f / g_vtxTransformed[i].w;
        g_vecProjected[i].x = g_vtxTransformed[i].x * g_vecProjected[i].w;
        g_vecProjected[i].y = g_vtxTransformed[i].y * g_vecProjected[i].w;
        g_vecProjected[i].z = g_vtxTransformed[i].z * g_vecProjected[i].w;

        RSP_Vtx_Clipping(i);

        if( gRSP.bLightingEnable )
        {
            g_normal.x = (float)vertcolors->nx;
            g_normal.y = (float)vertcolors->ny;
            g_normal.z = (float)vertcolors->nz;

            g_dwVtxDifColor[i] = LightVert(i);
            *(((uint8_t*)&(g_dwVtxDifColor[i]))+3) = vertcolors->a;    /* still use alpha from the vertex */
        }
        else
        {
            if( (gSP.geometryMode & G_SHADE) == 0 && gRSP.ucode < 5 )  /* Shade is disabled */
                g_dwVtxDifColor[i] = gRDP.primitiveColor;
            else    /* FLAT shade */
                g_dwVtxDifColor[i] = COLOR_RGBA(vertcolors->r, vertcolors->g, vertcolors->b, vertcolors->a);
        }

        if( options.bWinFrameMode )
            g_dwVtxDifColor[i] = COLOR_RGBA(vertcolors->r, vertcolors->g, vertcolors->b, vertcolors->a);

        SetVertexFog(i, (gSP.geometryMode & G_SHADE) != 0);
    }
}

void SetLightDirection(uint32_t dwLight, float x, float y, float z, float range)
{
    float w = 1;

    if (range == 0)
       w = sqrtf(x*x+y*y+z*z);

    gRSPlights[dwLight].x = x/w;
    gRSPlights[dwLight].y = y/w;
    gRSPlights[dwLight].z = z/w;
    gRSPlights[dwLight].range = range;
}

void ForceMainTextureIndex(int dwTile)
{
   /* Hack */
   if( dwTile == 1 && !rice_combiner.tex0Enabled && rice_combiner.tex1Enabled )
      gRSP.curTile = 0;
   else
      gRSP.curTile = dwTile;
}

/* the depths of the vertices drawn pulled towards the far plane, a tenth
   of what they were */
void HackZAll(void)
{
    uint32_t i;
    for( i=0; i<gRSP.numVertices; i++)
    {
        float w = g_vtxProjected5[i][3];
        g_vtxProjected5[i][2] = ((g_vtxProjected5[i][2]/w+9)/10)*w;
    }
}

void UpdateCombinedMatrix(void)
{
    if( gRSP.bMatrixIsUpdated )
    {
        MatrixMultiply(&gRSPworldProject, &gRSP.modelviewMtxs[gRSP.modelViewMtxTop], &gRSP.projectionMtxs[gRSP.projectionMtxTop]);
        gRSP.bMatrixIsUpdated = false;
        gRSP.bCombinedMatrixIsUpdated = true;
    }

    if( gRSP.bCombinedMatrixIsUpdated )
    {
        Matrix product;
        if( options.enableHackForGames == HACK_REVERSE_XY_COOR )
        {
            MatrixMultiply(&product, &gRSPworldProject, &reverseXY);
            gRSPworldProject = product;
        }
        if( options.enableHackForGames == HACK_REVERSE_Y_COOR )
        {
            MatrixMultiply(&product, &gRSPworldProject, &reverseY);
            gRSPworldProject = product;
        }
        gRSP.bCombinedMatrixIsUpdated = false;
    }
}


void SetAmbientLight(uint32_t color)
{
    gRSP.ambientLightColor = color;
    gRSP.fAmbientLightR = (float)RGBA_GETRED(gRSP.ambientLightColor);
    gRSP.fAmbientLightG = (float)RGBA_GETGREEN(gRSP.ambientLightColor);
    gRSP.fAmbientLightB = (float)RGBA_GETBLUE(gRSP.ambientLightColor);
}
