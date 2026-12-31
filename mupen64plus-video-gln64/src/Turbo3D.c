#include <retro_miscellaneous.h>
#include "Turbo3D.h"
#include "N64.h"
#include "RSP.h"
#include "RDP.h"
#include "gSP.h"
#include "gDP.h"
#include "OpenGL.h"

#include "../../Graphics/RDP/gDP_state.h"
#include "DepthBuffer.h"
#include "../../Graphics/HLE/Microcode/turbo3d.h"
#include "../../Graphics/HLE/Microcode/t3dux.h"

/******************Turbo3D microcode*************************/

/* @size bytes of RDRAM at @addr: NULL where the game's address has them past
 * its end */
static const void *rdram_at(uint32_t addr, uint32_t size)
{
   return addr + size <= RDRAMSize ? &gfx_info.RDRAM[addr & ~3u] : NULL;
}

/* the last G_SETTILE of such a list, for T3DUX */
static uint32_t setTile[2];

static void Turbo3D_ProcessRDP(uint32_t _cmds)
{
   uint32_t addr = RSP_SegmentToPhysical(_cmds);
   const uint32_t *w;

   if (addr < 4)
      return;
   __RSP.bLLE = true;
   while ((w = (const uint32_t*)rdram_at(addr, 8)) != NULL && w[0] + w[1] != 0)
   {
      const uint32_t w0 = w[0], w1 = w[1];

      addr      += 8;
      __RSP.cmd  = _SHIFTR( w0, 24, 8 );
      /* a texture rectangle's other two words */
      if (__RSP.cmd == 0xE4 || __RSP.cmd == 0xE5)
      {
         if ((w = (const uint32_t*)rdram_at(addr, 8)) == NULL)
            break;
         __RDP.w2 = w[0];
         __RDP.w3 = w[1];
         addr    += 8;
      }
      else if (__RSP.cmd == 0xF5)
      {
         setTile[0] = w0;
         setTile[1] = w1;
      }
      GBI.cmd[__RSP.cmd]( w0, w1 );
   }
   __RSP.bLLE = false;
}

static
void Turbo3D_LoadGlobState(uint32_t pgstate)
{
   uint32_t s;
	const uint32_t addr = RSP_SegmentToPhysical(pgstate);
	const struct T3DGlobState *gstate = (const struct T3DGlobState*)rdram_at(addr, sizeof(*gstate));
	uint32_t w0, w1;

	if (!gstate)
		return;
	w0 = gstate->othermode0;
	w1 = gstate->othermode1;
	gln64gDPSetOtherMode( _SHIFTR( w0, 0, 24 ),	// mode0
					 w1 );					// mode1

	for (s = 0; s < 16; ++s)
		gln64gSPSegment(s, gstate->segBases[s] & 0x00FFFFFF);

	gSPViewport(pgstate + 80);

	Turbo3D_ProcessRDP(gstate->rdpCmds);
}

/* Vertices which are where they go on the screen: x and y, and the depth, in
 * place of what one to transform has there */
static void Turbo3D_PlaceVertices(uint32_t addr, uint32_t count)
{
	uint32_t i;
	for (i = 0; i < count; ++i)
	{
		const uint32_t *w = (const uint32_t*)rdram_at(addr + i * 16, 16);
		struct SPVertex *vtx = &OGL.triangles.vertices[i];
		if (!w)
			break;
		vtx->w    = 1.0f;
		vtx->clip = 0;
		gln64gSPModifyVertex(i, G_MWO_POINT_XYSCREEN, w[0]);
		gln64gSPModifyVertex(i, G_MWO_POINT_ZSCREEN, w[1]);
	}
}

static
void Turbo3D_LoadObject(uint32_t pstate, uint32_t pvtx, uint32_t ptri)
{
   uint32_t w0, w1;
	uint32_t addr           = RSP_SegmentToPhysical(pstate);
	const struct T3DState *ostate = (const struct T3DState*)rdram_at(addr, sizeof(*ostate));
	uint32_t tile;

	if (!ostate)
		return;
	tile                = (ostate->textureState)&7;
	gSP.texture.tile    = tile;
	gSP.textureTile[0]  = &gDP.tiles[tile];
	gSP.textureTile[1]  = &gDP.tiles[(tile + 1) & 7];
	gSP.texture.scales  = 1.0f;
	gSP.texture.scalet  = 1.0f;

	w0   = ostate->othermode0;
	w1   = ostate->othermode1;
	gln64gDPSetOtherMode( _SHIFTR( w0, 0, 24 ),	// mode0
					 w1 );					// mode1

	if ((ostate->flag&1) == 0) //load matrix
		gSPForceMatrix(pstate + sizeof(struct T3DState));

	/* the object's alone, and the depth goes by the other mode */
	gln64gSPClearGeometryMode(~0u);
	gln64gSPSetGeometryMode(G_SHADING_SMOOTH | G_SHADE | G_ZBUFFER |
			((ostate->renderState & T3D_CULL_BACK) && !(ostate->flag & T3D_NO_XFM) ? G_CULL_BACK : 0));

	if (pvtx != 0) //load vtx
	{
		gln64gSPVertex(pvtx, ostate->vtxCount, ostate->flag & T3D_NO_XFM ? 0 : ostate->vtxV0);
		if (ostate->flag & T3D_NO_XFM)
			Turbo3D_PlaceVertices(RSP_SegmentToPhysical(pvtx), ostate->vtxCount);
	}

	Turbo3D_ProcessRDP(ostate->rdpCmds);

	if (ptri != 0)
   {
      unsigned t;
		addr = RSP_SegmentToPhysical(ptri);

		for (t = 0; t < ostate->triCount; ++t)
      {
			const struct T3DTriN *tri = (const struct T3DTriN*)rdram_at(addr, sizeof(*tri));
			if (!tri)
				break;
			addr += 4;
			gln64gSPTriangle(tri->v0, tri->v1, tri->v2);
		}
      OGL_DrawTriangles();
	}
}

/* @n vertices of T3DUX at @addr, their colors at @colors */
static void T3DUX_LoadVertices(uint32_t addr, uint32_t colors, uint32_t n)
{
	uint32_t i;
	const uint32_t *place = (const uint32_t*)rdram_at(addr, n * 8);
	const uint32_t *color = (const uint32_t*)rdram_at(colors, n * 4);

	if (!place || !color)
		return;
	if (gSP.geometryMode & G_LIGHTING)
		gln64gSPLightVectors(NULL);
	for (i = 0; i < n; ++i, place += 2)
	{
		struct SPVertex *vtx = &OGL.triangles.vertices[i];
		vtx->x = (float)(int16_t)(place[0] >> 16);
		vtx->y = (float)(int16_t)(place[0] & 0xFFFF);
		vtx->z = (float)(int16_t)(place[1] >> 16);
		vtx->s = vtx->t = 0.0f;
		vtx->r = (color[i] >> 24) * 0.0039215689f;
		vtx->g = (color[i] >> 16 & 0xFF) * 0.0039215689f;
		vtx->b = (color[i] >> 8 & 0xFF) * 0.0039215689f;
		vtx->a = (color[i] & 0xFF) * 0.0039215689f;
		gln64gSPProcessVertex(i);
	}
}

static void T3DUX_LoadObject(uint32_t pstate, uint32_t pvtx, uint32_t ptri, uint32_t pcol)
{
	const struct T3DUXState *o = (const struct T3DUXState*)rdram_at(RSP_SegmentToPhysical(pstate), sizeof(*o));
	const uint32_t attribs = RSP_SegmentToPhysical(pcol);
	const struct T3DUXTriN *tri;
	struct SPVertex *vertices = OGL.triangles.vertices;
	uint32_t n, at, t, i;

	if (!o)
		return;
	gSP.texture.tile    = 0;
	gSP.textureTile[0]  = &gDP.tiles[0];
	gSP.textureTile[1]  = &gDP.tiles[1];
	gSP.texture.scales  = 1.0f;
	gSP.texture.scalet  = 1.0f;

	gln64gDPSetOtherMode( _SHIFTR( o->othermode0, 0, 24 ), o->othermode1 );

	if ((o->matrixFlag & 1) == 0)
		gSPForceMatrix(pstate + sizeof(*o));

	gln64gSPClearGeometryMode(~0u);
	gln64gSPSetGeometryMode(G_SHADING_SMOOTH | G_SHADE | G_ZBUFFER | G_CULL_BACK);

	/* (after them there is room for the corners of a triangle at least) */
	n = MIN(o->vtxCount, VERTBUFF_SIZE - 3);
	if (pvtx != 0)
		T3DUX_LoadVertices(RSP_SegmentToPhysical(pvtx), attribs, n);

	Turbo3D_ProcessRDP(o->rdpCmds);

	if (ptri == 0 || !(tri = (const struct T3DUXTriN*)rdram_at(RSP_SegmentToPhysical(ptri), o->triCount * sizeof(*tri))))
		return;

	at = n;
	for (t = 0; t < o->triCount; ++t, ++tri)
	{
		const uint8_t v[3]   = { tri->v0, tri->v1, tri->v2 };
		const uint8_t tex[3] = { tri->v0tex, tri->v1tex, tri->v2tex };

		if (tri->pal != 0 && setTile[0] != 0 && T3DUX_TILE_PALETTE(setTile[1], tri->pal) != setTile[1])
		{
			OGL_DrawTriangles();
			setTile[1] = T3DUX_TILE_PALETTE(setTile[1], tri->pal);
			GBI.cmd[0xF5](setTile[0], setTile[1]);
		}
		if (v[0] >= n || v[1] >= n || v[2] >= n)
			continue;
		if (at + 3 > VERTBUFF_SIZE)
		{
			OGL_DrawTriangles();
			at = n;
		}
		/* a vertex has no attributes of its own: each corner is one more */
		for (i = 0; i < 3; ++i)
		{
			struct SPVertex *vtx = &vertices[at + i];
			const uint32_t *w;
			*vtx = vertices[v[i]];
			if (T3DUX_IS_TEXTURED(o) && (w = (const uint32_t*)rdram_at(attribs + tex[i] * 4, 4)))
			{
				vtx->s = _FIXED2FLOAT((int16_t)(*w >> 16), 5);
				vtx->t = _FIXED2FLOAT((int16_t)(*w & 0xFFFF), 5);
			}
			if (T3DUX_IS_FLAT(o) && (w = (const uint32_t*)rdram_at(attribs + tri->flag * 4, 4)))
			{
				vtx->r = (*w >> 24) * 0.0039215689f;
				vtx->g = (*w >> 16 & 0xFF) * 0.0039215689f;
				vtx->b = (*w >> 8 & 0xFF) * 0.0039215689f;
				vtx->a = (*w & 0xFF) * 0.0039215689f;
			}
		}
		OGL_AddTriangle(at, at + 1, at + 2);
		at += 3;
	}
	OGL_DrawTriangles();
	if (depthBuffer.current)
		depthBuffer.current->cleared = false;
	gDP.colorImage.height = (uint32_t)(MAX( gDP.colorImage.height, (uint32_t)gDP.scissor.lry ));
}

void RunTurbo3D(int ux)
{
	setTile[0] = setTile[1] = 0;
	do
   {
      const uint32_t *w = (const uint32_t*)rdram_at(__RSP.PC[__RSP.PCi], ux ? 24 : 16);
      const uint32_t pgstate = w ? w[0] : 0, pstate = w ? w[1] : 0;
      const uint32_t    pvtx = w ? w[2] : 0,   ptri = w ? w[3] : 0;

      if (pstate == 0)
      {
         __RSP.halt = 1;
         break;
      }
      if (pgstate != 0)
         Turbo3D_LoadGlobState(pgstate);
      if (ux)
         T3DUX_LoadObject(pstate, pvtx, ptri, w[4]);
      else
         Turbo3D_LoadObject(pstate, pvtx, ptri);

      /* Go to the next instruction */
      __RSP.PC[__RSP.PCi] += ux ? 24 : 16;
   }while (1);
}
