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

#ifndef _RICE_RENDER_BASE_H
#define _RICE_RENDER_BASE_H

#include "osal_preproc.h"
#include "Debugger.h"
#include "RSP_Parser.h"
#include "Video.h"

#include "../../Graphics/RSP/gSP_state.h"

/*
 *  Global variables defined in this file were moved out of Render class
 *  to make them be accessed faster
 */

#define RICE_MATRIX_STACK   60
#define MAX_TEXTURES         8

/* the RDP state and the textures bound, C's and C++'s */
typedef struct
{
    uint32_t  keyR;
    uint32_t  keyG;
    uint32_t  keyB;
    uint32_t  keyA;
    uint32_t  keyRGB;
    uint32_t  keyRGBA;
    float   fKeyA;
    
    uint32_t  fogColor;
    uint32_t  primitiveColor;
    uint32_t  envColor;
    uint32_t  primitiveDepth;
    uint32_t  primLODMin;
    uint32_t  primLODFrac;
    uint32_t  LODFrac;

    float   fPrimitiveDepth;
    float   fvFogColor[4];
    float   fvKeyCenter[4];         /* the key's center, and K4 */
    float   fvKeyScale[4];          /* its scale, and K5 */
    float   fvPrimitiveColor[4];
    float   fvEnvColor[4];

    uint32_t  fillColor;
    uint32_t  originalFillColor;
    uint32_t  blendColor;           /* 0xRRGGBBAA, as set_blend_color gives it */

    RDP_OtherMode otherMode;

    TileAdditionalInfo    tilesinfo[8];
    ScissorType scissor;

    bool    textureIsChanged;
    bool    texturesAreReloaded;
    bool    colorsAreReloaded;
} RDP_Options;

#ifdef __cplusplus
extern "C" {
#endif
extern RICE_ALIGN(16, RDP_Options gRDP);
extern RenderTexture g_textures[MAX_TEXTURES];

/* Render.c's: a rectangle filled */
bool RiceRender_FillRect(int nX0, int nY0, int nX1, int nY1, uint32_t dwColor);
#ifdef __cplusplus
}
#endif

/* the RSP state, the vertices and lights, C and C++ alike */
enum FillMode
{
    RICE_FILLMODE_WINFRAME,
    RICE_FILLMODE_SOLID,
};

enum { MAX_VERTS = 80 };        /* F3DLP.Rej supports up to 80 verts! */

#ifdef __cplusplus
extern "C" {
#endif

/* All these arrays are moved out of the class CRender */
/* to be accessed in faster speed */
extern RICE_ALIGN(16, XVECTOR4 g_vtxTransformed[MAX_VERTS]);
extern RICE_ALIGN(16, XVECTOR4 g_vecProjected[MAX_VERTS]);
extern float        g_vtxProjected5[1000][5];
extern float        g_vtxProjected5Clipped[2000][5];
extern VECTOR2      g_fVtxTxtCoords[MAX_VERTS];
extern uint32_t       g_dwVtxDifColor[MAX_VERTS];
/* extern uint32_t     g_dwVtxFlags[MAX_VERTS];            // Z_POS Z_NEG etc */

extern TLITVERTEX       g_vtxBuffer[1000];
extern unsigned short   g_vtxIndex[1000];

extern TLITVERTEX       g_clippedVtxBuffer[2000];
extern int              g_clippedVtxCount;

extern uint8_t            g_oglVtxColors[1000][4];
extern uint32_t           g_clipFlag2[MAX_VERTS];
extern float            g_fVtxFog[MAX_VERTS];      /* the shade's alpha as the blender has it, 0 to 1 */

extern TLITVERTEX       g_texRectTVtx[4];

/************************************************************************/
/*      Don't move                                                      */
/************************************************************************/

extern Light              gRSPlights[16];
extern RICE_ALIGN(16, Matrix   gRSPworldProject);
extern N64Light           gRSPn64lights[16];
extern RICE_ALIGN(16, Matrix   gRSPmodelViewTop);

/************************************************************************/
/*      Don't move                                                      */
/************************************************************************/
typedef struct 
{
    /************************************************************************/
    /*      Don't move                                                      */
    /************************************************************************/
    union {     
        struct {
            float   fAmbientLightR;
            float   fAmbientLightG;
            float   fAmbientLightB;
            float   fAmbientLightA;
        };
        float fAmbientColors[4];
    };
    /************************************************************************/
    /*      Don't move above                                                */
    /************************************************************************/
    bool    bTextureEnabled;
    uint32_t  curTile;
    float   fTexScaleX;
    float   fTexScaleY;

    RenderShadeMode shadeMode;
    bool    bCullFront;
    bool    bCullBack;
    bool    bLightingEnable;
    bool    bTextureGen;
    bool    bFogEnabled;
    bool    bZBufferEnabled;

    uint32_t  ambientLightColor;
    uint32_t  ambientLightIndex;

    uint32_t  projectionMtxTop;
    uint32_t  modelViewMtxTop;

    uint32_t  numVertices;
    uint32_t  maxVertexID;

    float   nVPLeftN, nVPTopN, nVPRightN, nVPBottomN, nVPWidthN, nVPHeightN;
    int     maxZ;
    int     clip_ratio_negx,    clip_ratio_negy,    clip_ratio_posx,    clip_ratio_posy;
    int     clip_ratio_left,    clip_ratio_top, clip_ratio_right,   clip_ratio_bottom;
    int     real_clip_scissor_left, real_clip_scissor_top,  real_clip_scissor_right,    real_clip_scissor_bottom;
    float   real_clip_ratio_negx,   real_clip_ratio_negy,   real_clip_ratio_posx,   real_clip_ratio_posy;

    Matrix  projectionMtxs[RICE_MATRIX_STACK];
    Matrix  modelviewMtxs[RICE_MATRIX_STACK];

    bool    bWorldMatrixIsUpdated;
    bool    bMatrixIsUpdated;
    bool    bCombinedMatrixIsUpdated;
    bool    bLightIsUpdated;

    int     DKRCMatrixIndex;
    int     DKRVtxCount;
    bool    DKRBillBoard;
    uint32_t  dwDKRVtxAddr;
    uint32_t  dwDKRMatrixAddr;
    Matrix  DKRMatrixes[4];
    XVECTOR4  DKRBaseVec;

    int     ucode;
    int     vertexMult; 
    bool    noNear;             /* the microcode cuts nothing at the near plane */
    bool    bCullsAsF3D;            /* gSPCullDisplayList's vertices are Fast3D's */


    float   vtxXMul;
    float   vtxXAdd;
    float   vtxYMul;
    float   vtxYAdd;

    /* Texture coordinates computation constants */
    float   tex0scaleX;
    float   tex0scaleY;
    float   tex1scaleX;
    float   tex1scaleY;
    float   tex0OffsetX;
    float   tex0OffsetY;
    float   tex1OffsetX;
    float   tex1OffsetY;
    float   texGenYRatio;
    float   texGenXRatio;


    uint32_t  flatVertex;       /* the one a flat triangle's colour is of, from 1; 0: they are smooth */
    bool    bGeometryGBI2;      /* the geometry mode's bits are F3DEX2's */
    int     clipRatio;          /* of the guard band (rsp_clip.h) */
    float   fViewScaleZ;            /* the viewport's for z, as the game gives them */
    float   fViewTransZ;
    int     branchByW;              /* the microcode branches by w (rsp_branch.h) */
    float   fFogMul;                /* the fog, 0 to 255: z / w by it */
    float   fFogOffset;             /* and this more */
} RSP_Options;


extern RICE_ALIGN(16, RSP_Options gRSP);

/* RenderBase.c's vertices, to C and C++ alike */
extern RICE_ALIGN(16, XVECTOR4 g_normal);
extern RICE_ALIGN(16, XVECTOR4 g_vtxNonTransformed[MAX_VERTS]);
extern FiddledVtx *g_pVtxBase;
extern uint32_t dwPDCIAddr;
/* the ucodes': the tile SetTile set last, Conker's texgen normals */
extern uint32_t lastSetTile;
extern uint32_t dwConkerVtxZAddr;
/* the texture scale hack seen this display list */
extern bool bHalfTxtScale;
/* the hacks' mirrors, x and y or y alone */
extern XMATRIX reverseXY;
extern XMATRIX reverseY;
void InitRenderBase(void);
void SetFogFactor(int16_t mul, int16_t offset);
bool IsTriangleVisible(uint32_t dwV0, uint32_t dwV1, uint32_t dwV2);
/* the ucodes' vertices, from RDRAM: the usual ones, Diddy Kong Racing's,
   Conker's and Rogue Squadron's */
void ProcessVertexData(uint32_t dwAddr, uint32_t dwV0, uint32_t dwNum);
void ProcessVertexDataDKR(uint32_t dwAddr, uint32_t dwV0, uint32_t dwNum);
void ProcessVertexDataConker(uint32_t dwAddr, uint32_t dwV0, uint32_t dwNum);
void ProcessVertexData_Rogue_Squadron(uint32_t dwXYZAddr, uint32_t dwColorAddr, uint32_t dwXYZCmd, uint32_t dwColorCmd);
void SetPrimitiveColor(uint32_t dwCol, uint32_t LODMin, uint32_t LODFrac);
void SetPrimitiveDepth(uint32_t z, uint32_t dwDZ);
void ForceMainTextureIndex(int dwTile);
void HackZAll(void);
/* a vertex's texture coordinates, texture 0's or both textures', moved
   onto the render texture they were loaded from */
void RiceRender_SetVertexUV(TLITVERTEX *v, const TexCord *t0);
void RiceRender_SetVertexUV2(TLITVERTEX *v, const TexCord *t0, const TexCord *t1);
void RiceRender_SetVertexUVf(TLITVERTEX *v, float s0, float t0);
void RiceRender_SetVertexUV2f(TLITVERTEX *v, float s0, float t0, float s1, float t1);
void UpdateCombinedMatrix(void);
void RSP_Vtx_Clipping(int i);
/* the lights' directions, for the vertices loaded next, if they are lit: by @m */
void LightVectors(const Matrix *m);
/* the color g_normal gives vertex @vidx */
uint32_t LightVert(int vidx);
/* The fog of vertex @i, placed and coloured: in its alpha, as the RSP has it,
 * where it is loaded with the mode on. What the blender fogs by is the alpha,
 * whatever it is; one not @shaded has no fog but the mode's. */
void SetVertexFog(uint32_t i, bool shaded);
void TexGen(float *s, float *t);
void SetLookAt(uint32_t which, float x, float y, float z);
void InitVertexTextureConstants(void);
/* whether there are @n vertices of @size bytes at @addr in RDRAM, and room for
 * them from the @v0th on */
bool RSP_VerticesFit(uint32_t addr, uint32_t v0, uint32_t n, uint32_t size);
/* gSPCullDisplayList: whether they are all past the same side of the view */
bool RSP_VerticesOutside(uint32_t first, uint32_t last);
bool PrepareTriangle(uint32_t dwV0, uint32_t dwV1, uint32_t dwV2);
/* the line @dwV0 to @dwV1, @halfWidth N64 pixels to each side, as two
   triangles (RenderBase.c) */
bool PrepareLine(uint32_t dwV0, uint32_t dwV1, float halfWidth);
void SetVertexXYZ(uint32_t vertex, float x, float y, float z);
void SetLightDirection(uint32_t dwLight, float x, float y, float z, float range);
void SetAmbientLight(uint32_t color);
/* RDP_Texture.h's: the tiles' textures for what is drawn next */
void PrepareTextures(void);
/* Render.c's and RiceRender.c's */
void RiceRender_SetCombinerAndBlender(void);
/* for what is no triangle: it has no shade, and so no fog */
void RiceRender_SetRectCombinerAndBlender(void);
bool RiceRender_DrawTriangles(void);
/* where it starts and where it ends, in the N64's pixels */
void RiceRender_SetViewport(float nLeft, float nTop, float nRight, float nBottom, int maxZ);
#ifdef __cplusplus
}
#endif

/* Before the VI has been programmed its width or height can be 0, which
 * makes the ratio infinite and the int viewport derived from it overflow;
 * keep the last usable scale until then. */
static INLINE void SetScreenMult(float fMultX, float fMultY)
{
    if (fMultX > 0.0f && fMultX < 65536.0f)
        windowSetting.fMultX = fMultX;
    if (fMultY > 0.0f && fMultY < 65536.0f)
        windowSetting.fMultY = fMultY;
}

static INLINE void SetLighting(bool bLighting) { gRSP.bLightingEnable = bLighting; }

/* generate texture coords? */
static INLINE void SetTextureGen(bool bTextureGen) { gRSP.bTextureGen = bTextureGen; }

#endif

