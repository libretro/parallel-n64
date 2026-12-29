#include "Turbo3D.h"
#include "N64.h"
#include "RSP.h"
#include "RDP.h"
#include "gSP.h"
#include "gDP.h"
#include "OpenGL.h"

#include "../../Graphics/RDP/gDP_state.h"
#include "../../Graphics/HLE/Microcode/turbo3d.h"

/******************Turbo3D microcode*************************/

/* @size bytes of RDRAM at @addr: NULL where the game's address has them past
 * its end */
static const void *rdram_at(uint32_t addr, uint32_t size)
{
   return addr + size <= RDRAMSize ? &gfx_info.RDRAM[addr & ~3u] : NULL;
}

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

void RunTurbo3D(void)
{
	do
   {
      const uint32_t *w = (const uint32_t*)rdram_at(__RSP.PC[__RSP.PCi], 16);
      const uint32_t pgstate = w ? w[0] : 0, pstate = w ? w[1] : 0;
      const uint32_t    pvtx = w ? w[2] : 0,   ptri = w ? w[3] : 0;

      if (pstate == 0)
      {
         __RSP.halt = 1;
         break;
      }
      if (pgstate != 0)
         Turbo3D_LoadGlobState(pgstate);
      Turbo3D_LoadObject(pstate, pvtx, ptri);

      /* Go to the next instruction */
      __RSP.PC[__RSP.PCi] += 16;
   }while (1);
}
