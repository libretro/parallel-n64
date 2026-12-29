#ifndef _GRAPHICS_HLE_MICROCODE_T3DUX_H
#define _GRAPHICS_HLE_MICROCODE_T3DUX_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* T3DUX, Turbo3D as Last Legion UX and Toukon Road have it. An object is six
 * words, the global state (turbo3d.h's), the object's, its vertices, its
 * triangles, its attributes and one more. A vertex is only a place, 8 bytes;
 * the attributes are of 4 each, first the vertices' colors in their order and
 * with them the texture coordinates, which the triangles say the numbers of. */

struct T3DUXState
{
	uint32_t renderState;
	uint8_t dmemVtxAddr;
	uint8_t vtxCount;       /* how many vertices? */
	uint8_t texmode;
	uint8_t geommode;
	uint8_t dmemVtxAttribsAddr;
	uint8_t attribsCount;   /* how many attributes? */
	uint8_t matrixFlag;     /* bit 0: no matrix, the last one is still there */
	uint8_t triCount;       /* how many triangles? */
	uint32_t rdpCmds;       /* ptr (segment address) to RDP DL */
	uint32_t othermode0;
	uint32_t othermode1;
};

struct T3DUXTriN
{
	uint8_t flag, v2, v1, v0;           /* flag is the flat color's number */
	uint8_t pal, v2tex, v1tex, v0tex;   /* the palette to go on with, if not 0 */
};

/* a triangle's color is one, not its vertices' */
#define T3DUX_IS_FLAT(o)      (((o)->geommode & 0x0F) == 0)
#define T3DUX_IS_TEXTURED(o)  ((o)->texmode != 1)

/* the second word of the last G_SETTILE, @w1, with a triangle's palette */
#define T3DUX_TILE_PALETTE(w1, pal) (((w1) & 0xF00FFFFFu) | (uint32_t)(pal) << 20)

#ifdef __cplusplus
}
#endif

#endif
