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
/* The renderer's state and what it asks of GL for it: the depth bias,
 * the alpha reference, the tiles' textures, the matrices reset and the
 * simple textured rectangle. C89. */
#ifndef _RICE_RENDER_STATE_H_
#define _RICE_RENDER_STATE_H_

#include <stdint.h>
#include <boolean.h>

#include "typedefs.h"
#include "Blender.h"
#include "Texture.h"
#include "TextureManager.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RiceRenderState
{
    uint32_t zBias;    /* the depth bias the triangles are drawn with */
    uint32_t alpha;    /* the alpha reference, from the RDP's blend colour */
    uint32_t alphaCut; /* the least alpha that is drawn, with the alpha test */
    float    edge[2];  /* rdp_edge.h's edge */
    bool     goes;     /* the blender's fog or blend color by an amount of the draw's: */
    float    toward[4];/* it, and the amount */
    uint64_t mux;      /* the combiner mux drawn with, for the hacks */
    CBlender *blender; /* the GL blender */
    TextureFilter filter; /* the textures' filter, min and mag alike */
    bool started;      /* RiceRender_Start has made the renderer */
} RiceRenderState;

extern RiceRenderState rice_render;

/* the state as a new renderer has it: no bias, alpha reference 0xFF */
void RiceRender_Reset(void);
/* the GL side readied: the display viewport, the vertex arrays and the
   texture units */
void RiceRender_Initialize(void);

void RiceRender_SetZBias(int bias);
void RiceRender_SetAlphaRef(uint32_t alpha);
void RiceRender_SetFogEnable(bool enable);

/* the other modes not covered by the combiner, the blender or the
   texture filter */
void RiceRender_InitOtherModes(void);
/* the combiner and blender, with the other modes, for what is drawn next */
void RiceRender_SetCombinerAndBlender(void);
/* the RDP's texture filter (RDP_TFILTER_), or the one forced */
void RiceRender_SetTextureFilter(uint32_t dwFilter);

/* tile drawn with handler, a tile of width by height texels; nothing
   changes when the tile has that texture already */
void RiceRender_SetCurrentTexture(int tile, CTexture *handler,
      uint32_t width, uint32_t height, TxtrCacheEntry *entry);
/* tile drawn with entry's texture, or with none (64 by 64) when there
   is no texture */
void RiceRender_SetCurrentTextureEntry(int tile, TxtrCacheEntry *entry);

/* the clip rectangle, the matrices, the depth bias and the vertices as
   a display list starts with them */
void RiceRender_RenderReset(void);
/* the RE2 scissor, or else the scissor with the clip ratio */
void RiceRender_UpdateScissor(void);

/* the renderer made and readied for drawing (Render.c) */
void RiceRender_Start(void);
/* the renderer gone; nothing happens when there is none */
void RiceRender_Stop(void);

/* the matrix stacks: a matrix loaded or multiplied in, pushed or not;
   the top popped; the combined matrix given whole */
void RiceRender_SetProjection(const XMATRIX *mat, bool bPush, bool bReplace);
void RiceRender_SetWorldView(const XMATRIX *mat, bool bPush, bool bReplace);
void RiceRender_PopProjection(void);
void RiceRender_PopWorldView(void);
void RiceRender_SetWorldProjectMatrix(const XMATRIX *mtx);
/* the combiner for the mux, made when it changed */
void RiceRender_SetMux(uint32_t dwMux0, uint32_t dwMux1);
void RiceRender_UpdateMux(void);
/* the tile textured with and its scale, when texturing is on */
void RiceRender_SetTextureEnableAndScale(int dwTile, bool bEnable, float fScaleX, float fScaleY);
/* a clip ratio from G_MW_CLIP's offset and value */
void RiceRender_SetClipRatio(uint32_t type, uint32_t w1);
/* a textured rectangle, its corners' texture coordinates flipped */
float RiceRender_RectDepth(void);
bool RiceRender_TexRect(int nX0, int nY0, int nX1, int nY1, float fS0, float fT0, float fScaleS, float fScaleT, bool colorFlag, uint32_t diffuseColor);
bool RiceRender_TexRectFlip(int nX0, int nY0, int nX1, int nY1, float fS0, float fT0, float fScaleS, float fScaleT);
/* the frame the CPU wrote, at the VI origin, put on screen (RenderExt.c) */
void RiceRender_DrawFrameBufferVI(void);

/* a rectangle in N64 pixels drawn with texture 0, its corners' texture
   coordinates (u0, v0) and (u1, v1) */
void RiceRender_DrawSimple2DTexture(float x0, float y0, float x1, float y1,
      float u0, float v0, float u1, float v1, COLOR dif, COLOR spe,
      float z, float rhw);

#ifdef __cplusplus
}
#endif

#endif
