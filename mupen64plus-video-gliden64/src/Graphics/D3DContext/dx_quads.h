#ifndef DX_QUADS_H
#define DX_QUADS_H

/* The D3D renderers' own shaders (dx_quads.c). C89. */

#include <stdint.h>

#include "vk_spirv.h"

#ifdef __cplusplus
extern "C" {
#endif

enum
{
   DXQ_VS = 0,           /* the rect as given, its four floats passed on */
   DXQ_FS_COPY,          /* TEX0 sampled at them */
   DXQ_FS_DEPTH_COPY,    /* depth: TEX0's red sampled at them */
   DXQ_FS_DEPTH_RESOLVE, /* depth: MS0's sample zero at the pixel */
   DXQ_FS_COLOR_RESOLVE, /* MS0's samples averaged at the texel they give */
   DXQ_FS_CLEAR,         /* them, as the colour */
   DXQ_COUNT
};

/* @samples: DXQ_FS_COLOR_RESOLVE's count. NULL if it did not fit. */
const uint32_t *dxq_write(spv_module *m, int kind, unsigned samples, unsigned *count);

#ifdef __cplusplus
}
#endif

#endif
