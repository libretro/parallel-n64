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
/* Rice's shaders on Vulkan, written as SPIR-V (vk_spirv.h). C89.
 *
 * One program does what each of RiceCombiner.c's GL programs does: the
 * combiner's four stages read their inputs by the indices pushed with each
 * draw (RiceCombiner_Ops); fog, the alpha test and the COPY and FILL cycles
 * are switched by the pushed flags. The same writer gives each combiner a
 * program of its own, built behind the draws while the shared one draws in
 * its place, the same. */
#ifndef RICE_VK_SHADERS_H
#define RICE_VK_SHADERS_H

#include <stdint.h>
#include "vk_spirv.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The uniform block, as it lies in memory (std140: vec4s only) */
typedef struct rice_vk_values
{
    float prim[4];
    float env[4];
    float env_frac[4];   /* LODFrac / 255 in each */
    float prim_frac[4];  /* primLODFrac / 255 in each */
    float fog_color[4];
    float fog[4];        /* the fog's min and max, the alpha test's reference */
    float fill[4];       /* the FILL cycle's colour */
    float key_center[4]; /* the key's center, and K4 */
    float key_scale[4];  /* its scale, and K5 */
} rice_vk_values;

/* ops[4 * stage + i]: A, B, C, D of the stages (cycle 0's colour, its
 * alpha, cycle 1's colour, its alpha), each a MUX_ below RICE_VK_INPUTS,
 * plus RICE_VK_INPUTS for a colour's alpha in its three */
#define RICE_VK_INPUTS 21
enum
{
    RICE_VK_USED0     = 1 << 0,   /* stage n is (A - B) * C + D: RICE_VK_USED0 << n */
    RICE_VK_SAT0      = 1 << 4,   /* and saturated: RICE_VK_SAT0 << n */
    RICE_VK_FOG       = 1 << 8,
    RICE_VK_ALPHA     = 1 << 9,   /* the alpha test */
    RICE_VK_COPY      = 1 << 10,  /* the COPY cycle: tile 0's texel */
    RICE_VK_FILL      = 1 << 11   /* the FILL cycle: the fill colour */
};

/* the vertex: clip position, colour, the tiles' coordinates, fog */
#define RICE_VK_VERTEX_STRIDE 52
#define RICE_VK_OFF_POS    0
#define RICE_VK_OFF_COLOR  16
#define RICE_VK_OFF_TC0    32
#define RICE_VK_OFF_TC1    40
#define RICE_VK_OFF_FOG    48

/* a combiner's own program: its ops, then its flags. FILL and COPY, whose
 * ops are zeros, get one only where no program can take its combiner from
 * what is pushed (Direct3D 9) */
#define RICE_VK_KEY 17

/* NULL if it did not fit. Valid until the next call on @m. */
const uint32_t *rice_vk_vertex(spv_module *m, unsigned *count);
/* the shared program, the combiner read from what each draw pushes */
const uint32_t *rice_vk_fragment(spv_module *m, unsigned *count);
/* a combiner's own (RICE_VK_KEY words): what the shared one draws with it */
const uint32_t *rice_vk_fragment_own(spv_module *m, const int *key, unsigned *count);

#ifdef __cplusplus
}
#endif

#endif
