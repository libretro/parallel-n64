/* Turbo3D (Dark Rift) and T3DUX (Last Legion UX, Toukon Road): their list is of objects, four words each, and not of
 * commands. Included by RSP_Parser.c, for its table of the RDP's commands. */
#ifndef _RSP_TURBO3D_H_
#define _RSP_TURBO3D_H_

#include "../../Graphics/HLE/Microcode/turbo3d.h"
#include "../../Graphics/HLE/Microcode/t3dux.h"

/* which it is, or neither: Turbo3D by its text, as no name of its own is in
 * its data */
static int RSP_WhichTurbo3D(uint32_t ucStart, uint32_t ucDStart)
{
    const uint32_t base = ucStart & 0x1fffffff;
    if (rsp_ucode_is_t3dux(gfx_info.RDRAM, g_dwRamSize, ucDStart))
        return UCODE_IS_T3DUX;
    return base + 4096 <= g_dwRamSize && encoding_crc32(0, gfx_info.RDRAM + base, 4096) == 0x2bdcfc8a ?
        UCODE_IS_TURBO3D : 0;
}

/* the last G_SETTILE of such a list, for T3DUX */
static uint32_t Turbo3D_SetTile[2];

/* @size bytes of RDRAM at the game's address @seg: NULL where they are past
 * its end */
static const uint32_t *Turbo3D_At(uint32_t seg, uint32_t size)
{
    const uint32_t addr = RSPSegmentAddr(seg) & 0x00FFFFFC;
    return addr + size <= g_dwRamSize ? (const uint32_t*)(gfx_info.RDRAM + addr) : NULL;
}

static void Turbo3D_OtherMode(uint32_t w0, uint32_t w1)
{
    Gfx mode;
    mode.words.w0 = 0xEF000000 | (w0 & 0x00FFFFFF);
    mode.words.w1 = w1;
    DLParser_RDPSetOtherMode(&mode);
}

/* a list of the RDP's own commands, to one that is all zeroes */
static void Turbo3D_ProcessRDP(uint32_t cmds)
{
    const uint32_t *w;

    if (cmds == 0)
        return;
    __RSP.bLLE = 1;
    while ((w = Turbo3D_At(cmds, 8)) != NULL && (w[0] | w[1]) != 0)
    {
        const uint32_t cmd = w[0] >> 24;
        cmds += 8;
        if (cmd == 0xE4 || cmd == 0xE5)
        {
            const uint32_t *rest = Turbo3D_At(cmds, 8);
            if (rest == NULL)
                break;
            __RDP.w2 = rest[0];
            __RDP.w3 = rest[1];
            cmds += 8;
        }
        else if (cmd == 0xF5)
        {
            Turbo3D_SetTile[0] = w[0];
            Turbo3D_SetTile[1] = w[1];
        }
        /* what an image set here is for is told from the next ten */
        __RDP.next       = Turbo3D_At(cmds, 80);
        __RDP.next_words = __RDP.next ? 20 : 0;
        if (cmd >= 0xE4)
            rdpListMap[cmd & 0x3F]((Gfx*)w);
    }
    __RSP.bLLE       = 0;
    __RDP.next_words = 0;
}

static void Turbo3D_LoadGlobState(uint32_t pgstate)
{
    int s;
    const struct T3DGlobState *g = (const struct T3DGlobState*)Turbo3D_At(pgstate, sizeof(*g));

    if (g == NULL)
        return;
    Turbo3D_OtherMode(g->othermode0, g->othermode1);
    /* (its own address is by the segments there were) */
    pgstate = (uint32_t)((const uint8_t*)g - (const uint8_t*)gfx_info.RDRAM);
    for (s = 0; s < 16; s++)
        gSP.segment[s] = g->segBases[s] & 0x00FFFFFF;
    ricegSPViewport(pgstate + 80);
    Turbo3D_ProcessRDP(g->rdpCmds);
}

static void Turbo3D_LoadVertices(uint32_t pvtx, uint32_t v0, uint32_t n, bool placed)
{
    uint32_t i;
    const uint32_t *w;

    if (v0 >= MAX_VERTS)
        return;
    if (n > MAX_VERTS - v0)
        n = MAX_VERTS - v0;
    if ((w = Turbo3D_At(pvtx, n * 16)) == NULL)
        return;
    ProcessVertexData((uint32_t)((const uint8_t*)w - (const uint8_t*)gfx_info.RDRAM), v0, n);
    status.dwNumVertices += n;
    /* they are where they go on the screen: x and y, and the depth, in place
     * of what one to transform has there */
    if (placed)
        for (i = 0; i < n; i++, w += 4)
        {
            g_vecProjected[v0 + i].w   = 1.0f;
            g_vtxTransformed[v0 + i].w = 1.0f;
            g_clipFlag2[v0 + i]        = 0;
            ricegSPModifyVertex(v0 + i, G_MWO_POINT_XYSCREEN, w[0]);
            ricegSPModifyVertex(v0 + i, G_MWO_POINT_ZSCREEN, w[1]);
        }
}

static void Turbo3D_LoadObject(uint32_t pstate, uint32_t pvtx, uint32_t ptri)
{
    const struct T3DState *o = (const struct T3DState*)Turbo3D_At(pstate, sizeof(*o));
    const uint32_t *tri;
    bool placed, added = false;
    uint32_t t;

    if (o == NULL)
        return;
    placed = (o->flag & T3D_NO_XFM) != 0;

    /* texels at their full size: it has no gSPTexture */
    RiceRender_SetTextureEnableAndScale(o->textureState & 7, true, 1/32.0f, 1/32.0f);
    Turbo3D_OtherMode(o->othermode0, o->othermode1);

    /* the object's alone, and the depth goes by the other mode */
    gSP.geometryMode = G_SHADING_SMOOTH | G_SHADE | G_ZBUFFER |
        ((o->renderState & T3D_CULL_BACK) && !placed ? G_CULL_BACK : 0);
    gRSP.bGeometryGBI2 = false;
    RSP_GFX_InitGeometryMode();

    if ((o->flag & T3D_NO_MTX) == 0)
        RSP_GFX_Force_Matrix((uint32_t)((const uint8_t*)(o + 1) - (const uint8_t*)gfx_info.RDRAM));
    if (pvtx != 0)
        Turbo3D_LoadVertices(pvtx, placed ? 0 : o->vtxV0, o->vtxCount, placed);

    Turbo3D_ProcessRDP(o->rdpCmds);

    if (ptri == 0 || (tri = Turbo3D_At(ptri, o->triCount * 4)) == NULL)
        return;
    status.primitiveType = PRIM_TRI1;
    for (t = 0; t < o->triCount; t++)
    {
        const uint32_t v0 = tri[t] >> 24, v1 = tri[t] >> 16 & 0xFF, v2 = tri[t] >> 8 & 0xFF;

        if (v0 >= MAX_VERTS || v1 >= MAX_VERTS || v2 >= MAX_VERTS || !IsTriangleVisible(v0, v1, v2))
            continue;
        if (!added)
        {
            if (rice_combiner.tex0Enabled || rice_combiner.tex1Enabled)
            {
                PrepareTextures();
                InitVertexTextureConstants();
            }
            RiceRender_SetCombinerAndBlender();
            added = true;
        }
        PrepareTriangle(v0, v1, v2);
    }
    if (added)
        RiceRender_DrawTriangles();
}

/* @n vertices of T3DUX, with the first of the attributes for their colors */
static void T3DUX_LoadVertices(uint32_t pvtx, uint32_t pcol, uint32_t n)
{
    uint32_t i;
    const uint32_t *place = Turbo3D_At(pvtx, n * 8);
    const uint32_t *color = Turbo3D_At(pcol, n * 4);

    if (place == NULL || color == NULL)
        return;
    UpdateCombinedMatrix();
    for (i = 0; i < n; i++, place += 2)
    {
        g_vtxNonTransformed[i].x = (float)(int16_t)(place[0] >> 16);
        g_vtxNonTransformed[i].y = (float)(int16_t)(place[0] & 0xFFFF);
        g_vtxNonTransformed[i].z = (float)(int16_t)(place[1] >> 16);
        Vec3Transform(&g_vtxTransformed[i], (XVECTOR3*)&g_vtxNonTransformed[i], &gRSPworldProject);
        g_vecProjected[i].w = 1.0f / g_vtxTransformed[i].w;
        g_vecProjected[i].x = g_vtxTransformed[i].x * g_vecProjected[i].w;
        g_vecProjected[i].y = g_vtxTransformed[i].y * g_vecProjected[i].w;
        g_vecProjected[i].z = g_vtxTransformed[i].z * g_vecProjected[i].w;
        RSP_Vtx_Clipping(i);
        g_dwVtxDifColor[i] = color[i] >> 8 | color[i] << 24;
        SetVertexFog(i, true);
    }
    status.dwNumVertices += n;
}

static void T3DUX_LoadObject(uint32_t pstate, uint32_t pvtx, uint32_t ptri, uint32_t pcol)
{
    const struct T3DUXState *o = (const struct T3DUXState*)Turbo3D_At(pstate, sizeof(*o));
    const uint32_t *tri;
    bool added = false;
    uint32_t t, i, n;

    if (o == NULL)
        return;
    RiceRender_SetTextureEnableAndScale(0, true, 1/32.0f, 1/32.0f);
    Turbo3D_OtherMode(o->othermode0, o->othermode1);

    gSP.geometryMode = G_SHADING_SMOOTH | G_SHADE | G_ZBUFFER | G_CULL_BACK;
    gRSP.bGeometryGBI2 = false;
    RSP_GFX_InitGeometryMode();

    if ((o->matrixFlag & 1) == 0)
        RSP_GFX_Force_Matrix((uint32_t)((const uint8_t*)(o + 1) - (const uint8_t*)gfx_info.RDRAM));
    n = o->vtxCount < MAX_VERTS ? o->vtxCount : MAX_VERTS;
    if (pvtx != 0)
        T3DUX_LoadVertices(pvtx, pcol, n);

    Turbo3D_ProcessRDP(o->rdpCmds);

    if (ptri == 0 || (tri = Turbo3D_At(ptri, o->triCount * 8)) == NULL)
        return;
    status.primitiveType = PRIM_TRI1;
    for (t = 0; t < o->triCount; t++, tri += 2)
    {
        const uint32_t v0 = tri[0] >> 24, v1 = tri[0] >> 16 & 0xFF, v2 = tri[0] >> 8 & 0xFF, pal = tri[1] & 0xFF;

        if (pal != 0 && Turbo3D_SetTile[0] != 0 && T3DUX_TILE_PALETTE(Turbo3D_SetTile[1], pal) != Turbo3D_SetTile[1])
        {
            if (added)
                RiceRender_DrawTriangles();
            added = false;
            Turbo3D_SetTile[1] = T3DUX_TILE_PALETTE(Turbo3D_SetTile[1], pal);
            DLParser_SetTile((Gfx*)Turbo3D_SetTile);
            status.primitiveType = PRIM_TRI1;
        }
        if (v0 >= n || v1 >= n || v2 >= n || !IsTriangleVisible(v0, v1, v2))
            continue;
        if (!added)
        {
            if (rice_combiner.tex0Enabled || rice_combiner.tex1Enabled)
            {
                PrepareTextures();
                InitVertexTextureConstants();
            }
            RiceRender_SetCombinerAndBlender();
            added = true;
        }
        /* the attributes are the triangle's: its vertices have them until the
         * next (it is in the GPU's as it is prepared) */
        for (i = 0; i < 3; i++)
        {
            const uint32_t v = tri[0] >> (24 - 8 * i) & 0xFF;
            const uint32_t *w;
            if (T3DUX_IS_TEXTURED(o) && (w = Turbo3D_At(pcol + (tri[1] >> (24 - 8 * i) & 0xFF) * 4, 4)) != NULL)
            {
                g_fVtxTxtCoords[v].x = (float)(int16_t)(*w >> 16);
                g_fVtxTxtCoords[v].y = (float)(int16_t)(*w & 0xFFFF);
            }
            if (T3DUX_IS_FLAT(o) && (w = Turbo3D_At(pcol + (tri[0] & 0xFF) * 4, 4)) != NULL)
            {
                g_dwVtxDifColor[v] = *w >> 8 | *w << 24;
                SetVertexFog(v, true);
            }
        }
        PrepareTriangle(v0, v1, v2);
    }
    if (added)
        RiceRender_DrawTriangles();
}

/* @which: RSP_WhichTurbo3D's */
static void RSP_RunTurbo3D(uint32_t list, int which)
{
    const uint32_t *w;
    const uint32_t size = which == UCODE_IS_T3DUX ? 24 : 16;

    Turbo3D_SetTile[0] = Turbo3D_SetTile[1] = 0;
    /* the list's own address has no segment */
    for (list &= 0x00FFFFFC; list + size <= g_dwRamSize; list += size)
    {
        w = (const uint32_t*)(gfx_info.RDRAM + list);
        if (w[1] == 0)
            break;
        if (w[0] != 0)
            Turbo3D_LoadGlobState(w[0]);
        if (which == UCODE_IS_T3DUX)
            T3DUX_LoadObject(w[1], w[2], w[3], w[4]);
        else
            Turbo3D_LoadObject(w[1], w[2], w[3]);
    }
}

#endif
