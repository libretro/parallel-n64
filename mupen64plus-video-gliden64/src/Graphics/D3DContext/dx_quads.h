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

/* What the motion pass's shaders are given at the push block's register:
 * parallel-RDP's upscaler_motion.vert and .frag's registers. */
typedef struct dxq_motion_push
{
   float inv_resolution[2];
   float translucent;
   float before;
   float origin[2];
   float farthest;
   float unused;
   /* what the frame before had its scene in (rdp_upscaler_geometry_t) */
   float view[4];
} dxq_motion_push;

/* The motion pass for a frontend's temporal upscaler, as parallel-RDP's
 * upscaler_motion.vert and .frag have it: rdp_upscaler_vertex_t in, the
 * motion (location 0, two floats) and the translucency (location 1) out.
 *
 * And for a renderer that keeps the name of the draw that wrote each pixel
 * (vkr_writer), read as VKR_BIND_TEX0: DXQ_MOTION_SOLID_VS leaves out what
 * may not have written all of its outline (DXQ_CUT_OUT in its name's high
 * half), and the WRITER pair draws each primitive where it is the pixel's
 * writer, or, told that it may be seen through, where it is a good part of
 * what is seen and nobody is. The
 * translucency is then whole for one that shows what was not in the frame
 * before (DXQ_FRESH in the name's high half); and where nothing is mixed
 * now, what it was in the frame before where the pixel was, VKR_BIND_TEX1,
 * told that there is one (before): what was mixed over it then is in its
 * history. All of it is in even levels, but that last, which goes no
 * further (parallel-RDP's upscaler_writer.frag). It is whole too for what
 * was not in the frame before's view. A frame shown again
 * (before 2) keeps the mask it had, TEX1 to both. DXQ_MOTION_SEEN_FS, after
 * the WRITER's vertex shader, is the rest of it: that alone (location 0),
 * of a primitive that may be seen through, by how much of the pixel is
 * mixed, which was kept with the names, and by how far apart it and what
 * is behind it moved, VKR_BIND_TEX1 (parallel-RDP's upscaler_seen.frag). */
enum
{
   DXQ_MOTION_VS = 0,
   DXQ_MOTION_FS,
   DXQ_MOTION_SOLID_VS,
   DXQ_MOTION_WRITER_VS,
   DXQ_MOTION_WRITER_FS,
   DXQ_MOTION_SEEN_FS,
   /* The depth an upscaler is given, of the pass's own, VKR_BIND_TEX0, over
    * the image (rdp_upscaler_ground's triangle, WRITER's vertex shader): how
    * far it is in steps, sixteen a doubling. An upscaler takes the motion of the
    * nearest of the pixels around, for the edges of things; on a floor that
    * is always the row below's, which goes faster. On one step none is
    * nearer (parallel-RDP's upscaler_steps.frag). */
   DXQ_MOTION_STEPS_FS,
   /* The mask (location 0) of what an upscaler moves so with something
    * nearer, where the frame before had something else: of that depth in
    * steps, VKR_BIND_TEX0, the motion, TEX1, and the depth drawn of the frame
    * before, VKR_BIND_NOISE, over the image too, after all else, the largest
    * kept (parallel-RDP's upscaler_beside.frag). */
   DXQ_MOTION_BESIDE_FS
};
#define DXQ_CUT_OUT 0x10000u
#define DXQ_FRESH   256.f /* and twice that: in front of the scene (upscaler_writer.frag), and four times
                           * and on: a level of how much it fades (upscaler_motion.h's UPSCALER_FADE) */
const uint32_t *dxq_write_motion(spv_module *m, int kind, unsigned *count);

/* The WRITER pair's translucency for what is under all of the primitives,
 * drawn before them over the whole image (rdp_upscaler_ground): whoever
 * wrote the pixels. Those nothing else is drawn on, of what cleared the
 * screen or a flat rectangle, have its motion, and their mask is what it
 * leaves them of the frame before's. */
#define DXQ_GROUND  -1.f

#ifdef __cplusplus
}
#endif

#endif
