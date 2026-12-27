/*
Copyright (C) 2002 Rice1964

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

#include <math.h>
#include "Render.h"
#include "Timing.h"

void RSP_GBI1_SpNoop(Gfx *gfx)
{
    SP_Timing(RSP_GBI1_SpNoop);

    if( (gfx+1)->words.cmd == 0x00 && gRSP.ucode >= 17 )
    {
        RSP_RDP_NOIMPL("Double SPNOOP, Skip remain ucodes, PC=%08X, Cmd1=%08X", __RSP.PC[__RSP.PCi], gfx->words.w1);
        RDP_GFX_PopDL();
        /* if( gRSP.ucode < 17 ) TriggerDPInterrupt(); */
    }
}

void RSP_GBI0_Mtx(Gfx *gfx)
{   
    uint32_t addr;
    SP_Timing(RSP_GBI0_Mtx);

    addr = RSPSegmentAddr((gfx->gbi0matrix.addr));

    if (addr + 64 > g_dwRamSize)
        return;

    LoadMatrix(addr);
    
    if (gfx->gbi0matrix.projection)
        RiceRender_SetProjection(&matToLoad, gfx->gbi0matrix.push, gfx->gbi0matrix.load);
    else
        RiceRender_SetWorldView(&matToLoad, gfx->gbi0matrix.push, gfx->gbi0matrix.load);
}


void RSP_GBI1_Reserved(Gfx *gfx)
{
    SP_Timing(RSP_GBI1_Reserved);
    RSP_RDP_NOIMPL("RDP: Reserved (0x%08x 0x%08x)", (gfx->words.w0), (gfx->words.w1));
}


void RSP_GBI1_MoveMem(Gfx *gfx)
{
    uint32_t addr;
    uint32_t type;
    SP_Timing(RSP_GBI1_MoveMem);

    type = ((gfx->words.w0)>>16)&0xFF;
    addr = RSPSegmentAddr((gfx->words.w1));

    switch (type) 
    {
       case F3D_MV_VIEWPORT:
          ricegSPViewport(addr);
          break;
       case G_MV_LOOKATY:
          break;
       case G_MV_LOOKATX:
          break;
       case G_MV_L0:
       case G_MV_L1:
       case G_MV_L2:
       case G_MV_L3:
       case G_MV_L4:
       case G_MV_L5:
       case G_MV_L6:
       case G_MV_L7:
          {
             uint32_t dwLight = (type - G_MV_L0)/2;
             ricegSPLight(addr, dwLight);
          }
          break;
       case G_MV_TXTATT:
          break;
       case G_MV_MATRIX_1:
          RSP_GFX_Force_Matrix(addr);
          break;
       case G_MV_MATRIX_2:
          break;
       case G_MV_MATRIX_3:
          break;
       case G_MV_MATRIX_4:
          break;
       default:
          RSP_RDP_NOIMPL("MoveMem: Unknown Move Type, cmd=%08X, %08X", gfx->words.w0, gfx->words.w1);
          break;
    }
}

void RSP_GBI0_Vtx(Gfx *gfx)
{
    uint32_t addr;
    int v0;
    int n;
    SP_Timing(RSP_GBI0_Vtx);

    n = gfx->gbi0vtx.n + 1;
    v0 = gfx->gbi0vtx.v0;
    addr = RSPSegmentAddr((gfx->gbi0vtx.addr));

    if ((v0 + n) > 80)
    {
        TRACE3("Warning, invalid vertex positions, N=%d, v0=%d, Addr=0x%08X", n, v0, addr);
        n = 32 - v0;
    }

    /* Check that address is valid... */
    if ((addr + n*16) > g_dwRamSize)
    {
        TRACE1("Vertex Data: Address out of range (0x%08x)", addr);
    }
    else
    {
        ProcessVertexData(addr, v0, n);
        status.dwNumVertices += n;
        DisplayVertexInfo(addr, v0, n);
    }
}


void RSP_GBI0_DL(Gfx *gfx)
{
    uint32_t addr;
    SP_Timing(RSP_GBI0_DL);

    addr = RSPSegmentAddr((gfx->gbi0dlist.addr)) & (g_dwRamSize-1);

    if( addr > g_dwRamSize )
    {
        RSP_RDP_NOIMPL("Error: DL addr = %08X out of range, PC=%08X", addr, __RSP.PC[__RSP.PCi] );
        addr &= (g_dwRamSize-1);
    }

    if( gfx->gbi0dlist.param == G_DL_PUSH )
        __RSP.PCi++;

    __RSP.PC[__RSP.PCi]        = addr;
    __RSP.countdown[__RSP.PCi] = MAX_DL_COUNT;
}


void RSP_GBI1_RDPHalf_Cont(Gfx *gfx)    
{
    SP_Timing(RSP_GBI1_RDPHalf_Cont);
}

void RSP_GBI1_RDPHalf_2(Gfx *gfx)       
{ 
    SP_Timing(RSP_GBI1_RDPHalf_2);
}

void RSP_GBI1_RDPHalf_1(Gfx *gfx)       
{
    SP_Timing(RSP_GBI1_RDPHalf_1);
}

/* 0xB5 outside the line ucodes: a quad, as two triangles. The line
   ucodes (L3DEX) have their own, RSP_L3DEX_Line3D */
void RSP_GBI1_Line3D(Gfx *gfx)
{
    bool bTrisAdded;
    uint32_t dwPC;
    status.primitiveType = PRIM_LINE3D;

    dwPC = __RSP.PC[__RSP.PCi];

    bTrisAdded = false;

    do {
        uint32_t dwV3  = gfx->ln3dtri2.v3/gRSP.vertexMult;
        uint32_t dwV0  = gfx->ln3dtri2.v0/gRSP.vertexMult;
        uint32_t dwV1  = gfx->ln3dtri2.v1/gRSP.vertexMult;
        uint32_t dwV2  = gfx->ln3dtri2.v2/gRSP.vertexMult;

        /* Do first tri */
        if (IsTriangleVisible(dwV0, dwV1, dwV2))
        {
            DEBUG_DUMP_VERTEXES("Line3D 1/2", dwV0, dwV1, dwV2);
            if (!bTrisAdded && (rice_combiner.tex0Enabled || rice_combiner.tex1Enabled))
            {
                PrepareTextures();
                InitVertexTextureConstants();
            }

            if( !bTrisAdded )
            {
                RiceRender_SetCombinerAndBlender();
            }

            bTrisAdded = true;
            PrepareTriangle(dwV0, dwV1, dwV2);
        }

        /* Do second tri */
        if (IsTriangleVisible(dwV2, dwV3, dwV0))
        {
            DEBUG_DUMP_VERTEXES("Line3D 2/2", dwV0, dwV1, dwV2);
            if (!bTrisAdded && (rice_combiner.tex0Enabled || rice_combiner.tex1Enabled))
            {
                PrepareTextures();
                InitVertexTextureConstants();
            }

            if( !bTrisAdded )
            {
                RiceRender_SetCombinerAndBlender();
            }

            bTrisAdded = true;
            PrepareTriangle(dwV2, dwV3, dwV0);
        }

        gfx++;
        dwPC += 8;
    } while (gfx->words.cmd == (uint8_t)RSP_LINE3D);

    __RSP.PC[__RSP.PCi] = dwPC-8;

    if (bTrisAdded)
        RiceRender_DrawTriangles();
}

/* ---- the line ucodes, L3DEX and L3DEX2: lines, and triangles drawn as
   their outlines, each line a quad on the screen (PrepareLine) ---- */

/* room in g_vtxBuffer for one more command's lines: three of six vertices */
#define LINES_ROOM (1000 - 18)

/* the lines added so far drawn, with no culling: a line has no facing */
static void RSP_Lines_Draw(void)
{
    bool cullFront = gRSP.bCullFront, cullBack = gRSP.bCullBack;

    if (gRSP.numVertices == 0)
        return;
    if (cullFront || cullBack)
        RiceGL_SetCullMode(false, false);
    RiceRender_DrawTriangles();
    if (cullFront || cullBack)
        RiceGL_SetCullMode(cullFront, cullBack);
}

/* the line @dwV0 to @dwV1, @wd as the ucode gives it: 1.5 + @wd/2 N64
   pixels wide, as GLideN64 has it; textures, combiner and blender set
   for the first */
static void RSP_Lines_Add(uint32_t dwV0, uint32_t dwV1, int wd, bool *bStarted)
{
    if (dwV0 >= MAX_VERTS || dwV1 >= MAX_VERTS || dwV0 == dwV1)
        return;
    if (!*bStarted)
    {
        if (rice_combiner.tex0Enabled || rice_combiner.tex1Enabled)
        {
            PrepareTextures();
            InitVertexTextureConstants();
        }
        RiceRender_SetCombinerAndBlender();
        *bStarted = true;
    }
    if (gRSP.numVertices > LINES_ROOM)
        RSP_Lines_Draw();
    PrepareLine(dwV0, dwV1, (1.5f + wd * 0.5f) * 0.5f);
}

/* the outline of the triangle @dwV0, @dwV1, @dwV2 */
static void RSP_Lines_AddTri(uint32_t dwV0, uint32_t dwV1, uint32_t dwV2, int wd, bool *bStarted)
{
    RSP_Lines_Add(dwV0, dwV1, wd, bStarted);
    RSP_Lines_Add(dwV1, dwV2, wd, bStarted);
    RSP_Lines_Add(dwV2, dwV0, wd, bStarted);
}

/* a run of one command, @gfx the first, its commands taken; the
   lines drawn */
#define RSP_LINES_RUN(gfx, body) \
    do { \
        uint32_t dwPC = __RSP.PC[__RSP.PCi]; \
        uint8_t cmd = (gfx)->words.cmd; \
        bool bStarted = false; \
        do { \
            body; \
            (gfx)++; \
            dwPC += 8; \
        } while ((gfx)->words.cmd == cmd); \
        __RSP.PC[__RSP.PCi] = dwPC - 8; \
        RSP_Lines_Draw(); \
    } while (0)

/* L3DEX's line: the ends, its width in the low byte */
void RSP_L3DEX_Line3D(Gfx *gfx)
{
    status.primitiveType = PRIM_LINE3D;
    RSP_LINES_RUN(gfx, RSP_Lines_Add(gfx->ln3dtri2.v0/gRSP.vertexMult,
          gfx->ln3dtri2.v1/gRSP.vertexMult, (int8_t)gfx->ln3dtri2.v2, &bStarted));
}

/* L3DEX's triangle, its outline */
void RSP_L3DEX_Tri1(Gfx *gfx)
{
    status.primitiveType = PRIM_LINE3D;
    RSP_LINES_RUN(gfx, RSP_Lines_AddTri(gfx->tri1.v0/gRSP.vertexMult,
          gfx->tri1.v1/gRSP.vertexMult, gfx->tri1.v2/gRSP.vertexMult, 0, &bStarted));
}

/* L3DEX's two triangles, their outlines */
void RSP_L3DEX_Tri2(Gfx *gfx)
{
    status.primitiveType = PRIM_LINE3D;
    RSP_LINES_RUN(gfx,
          RSP_Lines_AddTri(gfx->gbi1tri2.v0/gRSP.vertexMult,
             gfx->gbi1tri2.v1/gRSP.vertexMult, gfx->gbi1tri2.v2/gRSP.vertexMult, 0, &bStarted);
          RSP_Lines_AddTri(gfx->gbi1tri2.v3/gRSP.vertexMult,
             gfx->gbi1tri2.v4/gRSP.vertexMult, gfx->gbi1tri2.v5/gRSP.vertexMult, 0, &bStarted));
}

/* L3DEX2's line: the ends and the width in the first word */
void RSP_L3DEX2_Line3D(Gfx *gfx)
{
    status.primitiveType = PRIM_LINE3D;
    RSP_LINES_RUN(gfx, RSP_Lines_Add(((gfx->words.w0 >> 16) & 0xFF)/gRSP.vertexMult,
          ((gfx->words.w0 >> 8) & 0xFF)/gRSP.vertexMult, (int8_t)(gfx->words.w0 & 0xFF), &bStarted));
}

/* L3DEX2's triangle, its outline, the width in the top byte */
void RSP_L3DEX2_Tri1(Gfx *gfx)
{
    status.primitiveType = PRIM_LINE3D;
    RSP_LINES_RUN(gfx, RSP_Lines_AddTri(gfx->gbi2tri1.v0/gRSP.vertexMult,
          gfx->gbi2tri1.v1/gRSP.vertexMult, gfx->gbi2tri1.v2/gRSP.vertexMult,
          (int8_t)(gfx->words.w1 >> 24), &bStarted));
}

/* L3DEX2's two triangles, their outlines, the width in the top byte */
void RSP_L3DEX2_Tri2(Gfx *gfx)
{
    status.primitiveType = PRIM_LINE3D;
    RSP_LINES_RUN(gfx,
          RSP_Lines_AddTri(gfx->gbi2tri2.v0, gfx->gbi2tri2.v1, gfx->gbi2tri2.v2,
             (int8_t)(gfx->words.w1 >> 24), &bStarted);
          RSP_Lines_AddTri(gfx->gbi2tri2.v3, gfx->gbi2tri2.v4, gfx->gbi2tri2.v5,
             (int8_t)(gfx->words.w1 >> 24), &bStarted));
}


void RSP_GBI1_ClearGeometryMode(Gfx *gfx)
{
    uint32_t dwMask;
    SP_Timing(RSP_GBI1_ClearGeometryMode);
    dwMask = ((gfx->words.w1));

    gSP.geometryMode &= ~dwMask;
    gRSP.bGeometryGBI2 = false;
    RSP_GFX_InitGeometryMode();
}



void RSP_GBI1_SetGeometryMode(Gfx *gfx)
{
    uint32_t dwMask;
    SP_Timing(RSP_GBI1_SetGeometryMode);
    dwMask = ((gfx->words.w1));

    gSP.geometryMode |= dwMask;
    gRSP.bGeometryGBI2 = false;
    RSP_GFX_InitGeometryMode();
}


void RSP_GBI1_EndDL(Gfx *gfx)
{
    SP_Timing(RSP_GBI1_EndDL);
    RDP_GFX_PopDL();
}


void RSP_GBI1_SetOtherModeL(Gfx *gfx)
{
    Gfx tempgfx;
    SP_Timing(RSP_GBI1_SetOtherModeL);

    if (g_otherModeOfRDP)
    {
        tempgfx.words.w0 = gDP.otherMode.h;
        tempgfx.words.w1 = (gDP.otherMode.l & ~rsp_othermode_mask_s2dex(gfx->words.w0)) | gfx->words.w1;
    }
    else
    {
        rsp_othermode_l_f3d(&g_ownOtherMode, gfx->words.w0, gfx->words.w1);
        tempgfx.words.w0 = g_ownOtherMode.h;
        tempgfx.words.w1 = g_ownOtherMode.l;
    }
    DLParser_RDPSetOtherMode(&tempgfx);
}


void RSP_GBI1_SetOtherModeH(Gfx *gfx)
{
    Gfx tempgfx;
    SP_Timing(RSP_GBI1_SetOtherModeH);

    if (g_otherModeOfRDP)
    {
        tempgfx.words.w0 = (gDP.otherMode.h & ~rsp_othermode_mask_s2dex(gfx->words.w0)) | gfx->words.w1;
        tempgfx.words.w1 = gDP.otherMode.l;
    }
    else
    {
        rsp_othermode_h_f3d(&g_ownOtherMode, gfx->words.w0, gfx->words.w1);
        tempgfx.words.w0 = g_ownOtherMode.h;
        tempgfx.words.w1 = g_ownOtherMode.l;
    }
    DLParser_RDPSetOtherMode(&tempgfx);
}


void RSP_GBI1_Texture(Gfx *gfx)
{
    float fTextureScaleT;
    float fTextureScaleS;
    SP_Timing(RSP_GBI1_Texture);

    fTextureScaleS = (float)(gfx->texture.scaleS) / (65536.0f * 32.0f);
    fTextureScaleT = (float)(gfx->texture.scaleT) / (65536.0f * 32.0f);

    if( (((gfx->words.w1)>>16)&0xFFFF) == 0xFFFF )
        fTextureScaleS = 1/32.0f;
    else if( (((gfx->words.w1)>>16)&0xFFFF) == 0x8000 )
        fTextureScaleS = 1/64.0f;

    if( (((gfx->words.w1)    )&0xFFFF) == 0xFFFF )
        fTextureScaleT = 1/32.0f;
    else if( (((gfx->words.w1)    )&0xFFFF) == 0x8000 )
        fTextureScaleT = 1/64.0f;

    if( gRSP.ucode == 6 )
    {
        if( fTextureScaleS == 0 )   fTextureScaleS = 1.0f/32.0f;
        if( fTextureScaleT == 0 )   fTextureScaleT = 1.0f/32.0f;
    }

    gSP.texture.level = gfx->texture.level;
    RiceRender_SetTextureEnableAndScale(gfx->texture.tile, gfx->texture.enable_gbi0, fTextureScaleS, fTextureScaleT);

    /* What happens if these are 0? Interpret as 1.0f? */
}

void RSP_GBI1_MoveWord(Gfx *gfx)
{
   SP_Timing(RSP_GBI1_MoveWord);

   switch (gfx->gbi0moveword.type)
   {
      case G_MW_MATRIX:
         RSP_RDP_InsertMatrix(gfx);
         break;
      case G_MW_NUMLIGHT:
         {
            uint32_t dwNumLights = (((gfx->gbi0moveword.value)-0x80000000)/32)-1;

            gRSP.ambientLightIndex = dwNumLights;
            ricegSPNumLights(dwNumLights);
         }
         break;
      case G_MW_CLIP:
         {
            switch (gfx->gbi0moveword.offset)
            {
               case G_MWO_CLIP_RNX:
               case G_MWO_CLIP_RNY:
               case G_MWO_CLIP_RPX:
               case G_MWO_CLIP_RPY:
                  RiceRender_SetClipRatio(gfx->gbi0moveword.offset, gfx->gbi0moveword.value);
                  break;
               default:
                  break;
            }
         }
         break;
      case G_MW_SEGMENT:
         {
            uint32_t dwSegment = (gfx->gbi0moveword.offset >> 2) & 0xF;
            uint32_t dwBase    = (gfx->gbi0moveword.value)&0x00FFFFFF;

            gSP.segment[dwSegment] = dwBase;
         }
         break;
      case G_MW_FOG:
         {
            uint16_t wMult = (uint16_t)(((gfx->gbi0moveword.value) >> 16) & 0xFFFF);
            uint16_t wOff  = (uint16_t)(((gfx->gbi0moveword.value)      ) & 0xFFFF);

            float fMult    = (float)(short)wMult;
            float fOff     = (float)(short)wOff;

            float rng      = 128000.0f / fMult;
            float fMin     = 500.0f - (fOff*rng/256.0f);
            float fMax     = rng + fMin;

#if 0
            if( fMult <= 0 || fMin > fMax || fMax < 0 || fMin > 1000 )
#else
            if( fMult <= 0 || fMax < 0 )
#endif
            {
               /* Hack */
               fMin = 996;
               fMax = 1000;
               fMult = 0;
               fOff = 1;
            }

            SetFogMinMax(fMin, fMax, fMult, fOff);
         }
         break;
      case G_MW_LIGHTCOL:
         {
            uint32_t dwLight = gfx->gbi0moveword.offset / 0x20;
            uint32_t dwField = (gfx->gbi0moveword.offset & 0x7);

            switch (dwField)
            {
               case 0:
                  if (dwLight == gRSP.ambientLightIndex)
                     SetAmbientLight( ((gfx->gbi0moveword.value)>>8) );
                  else
                     ricegSPLightColor(dwLight, gfx->gbi0moveword.value);
                  break;

               case 4:
                  break;

               default:
                  break;
            }
         }
         break;
      case G_MW_POINTS:
         {
            uint32_t vtx   = gfx->gbi0moveword.offset/40;
            uint32_t where = gfx->gbi0moveword.offset - vtx*40;
            ricegSPModifyVertex(vtx, where, gfx->gbi0moveword.value);
         }
         break;
      case G_MW_PERSPNORM:
         /* if( word1 != 0x1A ) DebuggerAppendMsg("PerspNorm: 0x%04x", (short)word1); */
         break;
      default:
         RSP_RDP_NOIMPL("Unknown MoveWord, %08X, %08X", gfx->words.w0, gfx->words.w1);
         break;
   }

}


void RSP_GBI1_PopMtx(Gfx *gfx)
{
    SP_Timing(RSP_GBI1_PopMtx);

    /* Do any of the other bits do anything? */
    /* So far only Extreme-G seems to Push/Pop projection matrices */

    if (gfx->gbi0popmatrix.projection)
        RiceRender_PopProjection();
    else
        RiceRender_PopWorldView();
}


void RSP_GBI1_CullDL(Gfx *gfx)
{
    uint32_t i;
    uint32_t dwVLast;
    uint32_t dwVFirst;
    SP_Timing(RSP_GBI1_CullDL);

    if( g_curRomInfo.bDisableCulling )
        return; /* Disable Culling */

    dwVFirst = ((gfx->words.w0) & 0xFFF) / gRSP.vertexMult;
    dwVLast = (((gfx->words.w1)) & 0xFFF) / gRSP.vertexMult;

    /* Mask into range */
    dwVFirst &= 0x1f;
    dwVLast &= 0x1f;

    if( dwVLast < dwVFirst )
       return;
    if( !gRSP.bRejectVtx )
       return;

    for (i = dwVFirst; i <= dwVLast; i++)
    {
        if (g_clipFlag[i] == 0)
        {
            return;
        }
    }

    status.dwNumDListsCulled++;


    RDP_GFX_PopDL();
}



void RSP_GBI1_Tri1(Gfx *gfx)
{
    uint32_t dwPC;
    bool bTexturesAreEnabled;
    bool bTrisAdded;
    status.primitiveType = PRIM_TRI1;
    bTrisAdded = false;
    bTexturesAreEnabled = (rice_combiner.tex0Enabled || rice_combiner.tex1Enabled);

    /* While the next command pair is Tri1, add vertices */
    dwPC = __RSP.PC[__RSP.PCi];
    
    do
    {
        uint32_t dwV0 = gfx->tri1.v0/gRSP.vertexMult;
        uint32_t dwV1 = gfx->tri1.v1/gRSP.vertexMult;
        uint32_t dwV2 = gfx->tri1.v2/gRSP.vertexMult;

        if (IsTriangleVisible(dwV0, dwV1, dwV2))
        {
            if (!bTrisAdded)
            {
                if( bTexturesAreEnabled )
                {
                    PrepareTextures();
                    InitVertexTextureConstants();
                }
                RiceRender_SetCombinerAndBlender();
                bTrisAdded = true;
            }
            /* its command says of which vertex a flat one's colour is */
            if (gRSP.flatVertex)
                gRSP.flatVertex = 1 + (gfx->tri1.flag & 3) % 3;
            PrepareTriangle(dwV0, dwV1, dwV2);
        }

        gfx++;
        dwPC += 8;

    } while (gfx->words.cmd == (uint8_t)RSP_TRI1);

    if (gRSP.flatVertex)
        gRSP.flatVertex = 1;

    __RSP.PC[__RSP.PCi] = dwPC-8;

    if (bTrisAdded) 
        RiceRender_DrawTriangles();
}


void RSP_GBI0_Tri4(Gfx *gfx)
{
    bool bTrisAdded;
    uint32_t dwPC;
    uint8_t *rdram_u8 = (uint8_t*)gfx_info.RDRAM;
    uint32_t w0 = gfx->words.w0;
    uint32_t w1 = gfx->words.w1;

    status.primitiveType = PRIM_TRI2;

    /* While the next command pair is Tri2, add vertices */
    dwPC = __RSP.PC[__RSP.PCi];

    bTrisAdded = false;

    do
    {
       int i;

       for( i=0; i<4; i++)
       {
          uint32_t v0   = (w1>>(4+(i<<3))) & 0xF;
          uint32_t v1   = (w1>>(  (i<<3))) & 0xF;
          uint32_t v2   = (w0>>(  (i<<2))) & 0xF;
          bool bVisible = IsTriangleVisible(v0, v2, v1);

          if (bVisible)
          {
             DEBUG_DUMP_VERTEXES("Tri4_PerfectDark 1/2", v0, v1, v2);
             if (!bTrisAdded && (rice_combiner.tex0Enabled || rice_combiner.tex1Enabled))
             {
                PrepareTextures();
                InitVertexTextureConstants();
             }

             if( !bTrisAdded )
                RiceRender_SetCombinerAndBlender();

             bTrisAdded = true;
             PrepareTriangle(v0, v2, v1);
          }
       }

       w0  = *(uint32_t *)(rdram_u8 + dwPC+0);
       w1  = *(uint32_t *)(rdram_u8 + dwPC+4);
       dwPC += 8;

    } while (((w0)>>24) == (uint8_t)RSP_TRI2);

    __RSP.PC[__RSP.PCi] = dwPC-8;

    if (bTrisAdded) 
        RiceRender_DrawTriangles();
    
    gRSP.DKRVtxCount=0;
}

/* Nintro64 uses Sprite2d */


void RSP_RDP_Nothing(Gfx *gfx)
{
    SP_Timing(RSP_RDP_Nothing);

    if( options.bEnableHacks )
        return;
    
    __RSP.PCi = -1;
}


void RSP_RDP_InsertMatrix(Gfx *gfx)
{
    float fraction;

    UpdateCombinedMatrix();

    if ((gfx->words.w0) & 0x20)
    {
        int x = ((gfx->words.w0) & 0x1F) >> 1;
        int y = x >> 2;
        x &= 3;

        fraction = ((gfx->words.w1)>>16)/65536.0f;
        gRSPworldProject.m[y][x] = (float)(int)gRSPworldProject.m[y][x];
        gRSPworldProject.m[y][x] += fraction;

        fraction = ((gfx->words.w1)&0xFFFF)/65536.0f;
        gRSPworldProject.m[y][x+1] = (float)(int)gRSPworldProject.m[y][x+1];
        gRSPworldProject.m[y][x+1] += fraction;
    }
    else
    {
       float integer;
       int x = ((gfx->words.w0) & 0x1F) >> 1;
       int y = x >> 2;
       x &= 3;

       integer = (float)(short)((gfx->words.w1)>>16);
       fraction = (float)fabs(gRSPworldProject.m[y][x] - (int)gRSPworldProject.m[y][x]);

       if(integer >= 0.0f)
          gRSPworldProject.m[y][x] = integer + fraction;
       else
          gRSPworldProject.m[y][x] = integer - fraction;


       integer = (float)(short)((gfx->words.w1)&0xFFFF);
       fraction = (float)fabs(gRSPworldProject.m[y][x+1] - (int)gRSPworldProject.m[y][x+1]);

       if(integer >= 0.0f)
          gRSPworldProject.m[y][x+1] = integer + fraction;
       else
          gRSPworldProject.m[y][x+1] = integer - fraction;
    }

    gRSP.bMatrixIsUpdated = false;
    gRSP.bCombinedMatrixIsUpdated = true;
}

