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

#include "Render.h"
#include "Timing.h"

void RSP_GBI1_Vtx(Gfx *gfx)
{
    uint32_t addr = RSPSegmentAddr((gfx->gbi1vtx.addr));
    uint32_t v0  = gfx->gbi1vtx.v0;
    uint32_t n   = gfx->gbi1vtx.n;


    if (addr > g_dwRamSize)
        return;

    if ((v0 + n) > 80)
        return;

    /* addr passing the test above only bounds the first vertex; the read
     * inside ProcessVertexData spans n*16 bytes, so bound the end too
     * (GBI0 and GBI2 already check addr + n*16). */
    if ((addr + n * 16) > g_dwRamSize)
        return;

    ProcessVertexData(addr, v0, n);
    status.dwNumVertices += n;
    DisplayVertexInfo(addr, v0, n);
}

void RSP_GBI1_ModifyVtx(Gfx *gfx)
{
    SP_Timing(RSP_GBI1_ModifyVtx);

    if( gRSP.ucode == 5 && ((gfx->words.w0)&0x00FFFFFF) == 0 && ((gfx->words.w1)&0xFF000000) == 0x80000000 )
    {
        DLParser_Bomberman2TextRect(gfx);
    }
    else
    {
       uint32_t where    = ((gfx->words.w0) >> 16) & 0xFF;
       uint32_t vtx      = (((gfx->words.w0)      ) & 0xFFFF) / 2;
       uint32_t val      = (gfx->words.w1);

       if( vtx > 80 )
          return;

       /* Data for other commands? */
       switch (where)
       {
          case G_MWO_POINT_RGBA:
          case G_MWO_POINT_XYSCREEN:
          case G_MWO_POINT_ZSCREEN:
          case G_MWO_POINT_ST:
             ricegSPModifyVertex(vtx, where, val);
             break;
          default:
             RSP_RDP_NOIMPL("RSP_GBI1_ModifyVtx: Setting unk value: 0x%02x, 0x%08x", where, val);
             break;
       }
    }
}

void RSP_GBI1_Tri2(Gfx *gfx)
{
    uint32_t dwPC;
    bool bTexturesAreEnabled;
    bool bTrisAdded;
    status.primitiveType = PRIM_TRI2;
    bTrisAdded = false;
    bTexturesAreEnabled = (rice_combiner.tex0Enabled || rice_combiner.tex1Enabled);

    /* While the next command pair is Tri2, add vertices */
    dwPC = __RSP.PC[__RSP.PCi];

    do {
        /* Vertex indices are multiplied by 10 for Mario64, by 2 for MarioKart */
        uint32_t dwV0 = gfx->gbi1tri2.v0/gRSP.vertexMult;
        uint32_t dwV1 = gfx->gbi1tri2.v1/gRSP.vertexMult;
        uint32_t dwV2 = gfx->gbi1tri2.v2/gRSP.vertexMult;

        uint32_t dwV3 = gfx->gbi1tri2.v3/gRSP.vertexMult;
        uint32_t dwV4 = gfx->gbi1tri2.v4/gRSP.vertexMult;
        uint32_t dwV5 = gfx->gbi1tri2.v5/gRSP.vertexMult;

        /* Do first tri */
        if (IsTriangleVisible(dwV0, dwV1, dwV2))
        {
            DEBUG_DUMP_VERTEXES("Tri2 1/2", dwV0, dwV1, dwV2);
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
            PrepareTriangle(dwV0, dwV1, dwV2);
        }

        /* Do second tri */
        if (IsTriangleVisible(dwV3, dwV4, dwV5))
        {
            DEBUG_DUMP_VERTEXES("Tri2 2/2", dwV3, dwV4, dwV5);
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
            PrepareTriangle(dwV3, dwV4, dwV5);
        }
        
        gfx++;
        dwPC += 8;
    } while( gfx->words.cmd == (uint8_t)RSP_TRI2);


    __RSP.PC[__RSP.PCi] = dwPC-8;


    if (bTrisAdded) 
        RiceRender_DrawTriangles();
}

extern XVECTOR4 g_vtxNonTransformed[MAX_VERTS];

void RSP_GBI1_BranchZ(Gfx *gfx)
{
   uint32_t vtx;
   uint8_t *rdram_u8 = (uint8_t*)gfx_info.RDRAM;
    SP_Timing(RSP_GBI1_BranchZ);

    vtx = ((gfx->words.w0)&0xFFF)>>1;
    if (vtx >= MAX_VERTS)
        return;

    if( rsp_branch_less(g_vtxTransformed[vtx].z, g_vtxTransformed[vtx].w, gRSP.fViewScaleZ, gRSP.fViewTransZ,
             gfx->words.w1, gRSP.branchByW) || g_curRomInfo.bForceDepthBuffer )
    {
        uint32_t dwPC = __RSP.PC[__RSP.PCi];       /* This points to the next instruction */
        uint32_t dwDL = *(uint32_t *)(rdram_u8 + dwPC-12);
        uint32_t dwAddr = RSPSegmentAddr(dwDL);

        __RSP.PC[__RSP.PCi]        = dwAddr;
        __RSP.countdown[__RSP.PCi] = MAX_DL_COUNT;
    }
}

void RSP_GBI1_LoadUCode(Gfx *gfx)
{
   uint32_t ucode;
   uint32_t dwUcDStart;
   uint32_t dwSize;
   uint32_t dwUcStart;
   uint32_t dwPC;
   uint8_t *rdram_u8 = (uint8_t*)gfx_info.RDRAM;
    SP_Timing(RSP_GBI1_LoadUCode);

    /* TRACE0("Load ucode"); */
    dwPC = __RSP.PC[__RSP.PCi];
    dwUcStart = RSPSegmentAddr((gfx->words.w1));
    dwSize = ((gfx->words.w0)&0xFFFF)+1;
    dwUcDStart = RSPSegmentAddr(*(uint32_t *)(rdram_u8 + dwPC-12));

    ucode = DLParser_CheckUcode(dwUcStart, dwUcDStart, dwSize, 8);
    RSP_SetUcode(ucode, ucodeCheckedLines, dwUcStart, dwUcDStart, dwSize);
    rsp_othermode_start(&g_ownOtherMode, gfx_info.RDRAM, g_dwRamSize, dwUcDStart);
    rsp_s2dex_reset_status(gSP.status);
    gSP.objRendermode = 0;
}

void RSP_GFX_Force_Matrix(uint32_t dwAddr)
{
    if (dwAddr + 64 > g_dwRamSize)
    {
        DebuggerAppendMsg("ForceMtx: Address invalid (0x%08x)", dwAddr);
        return;
    }

    /* Load matrix from dwAddr */
    LoadMatrix(dwAddr);

    RiceRender_SetWorldProjectMatrix(&matToLoad);
}


void DisplayVertexInfo(uint32_t dwAddr, uint32_t dwV0, uint32_t dwN)
{
}

/* S2DEX uses this - 0xc1 */
void RSP_S2DEX_SPObjLoadTxtr_Ucode1(Gfx *gfx)
{
    SP_Timing(RSP_S2DEX_SPObjLoadTxtr_Ucode1);

    /* Add S2DEX ucode supporting to F3DEX, see game DT and others */
    status.bUseModifiedUcodeMap = true;
    RSP_SetUcode(1, false, 0, 0, 0);
    g_otherModeOfRDP = true;
    memcpy( &LoadedUcodeMap, &ucodeMap1, sizeof(UcodeMap));
    
    LoadedUcodeMap[S2DEX_OBJ_MOVEMEM]     = &RSP_S2DEX_OBJ_MOVEMEM;
    LoadedUcodeMap[S2DEX_OBJ_LOADTXTR]    = &RSP_S2DEX_SPObjLoadTxtr;
    LoadedUcodeMap[S2DEX_OBJ_LDTX_SPRITE] = &RSP_S2DEX_SPObjLoadTxSprite;
    LoadedUcodeMap[S2DEX_OBJ_LDTX_RECT]   = &RSP_S2DEX_SPObjLoadTxRect;
    LoadedUcodeMap[S2DEX_OBJ_LDTX_RECT_R] = &RSP_S2DEX_SPObjLoadTxRectR;

    RSP_S2DEX_SPObjLoadTxtr(gfx);
}

