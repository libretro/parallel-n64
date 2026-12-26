#ifndef VKR_STATES_H
#define VKR_STATES_H

/* Every state a generic pipeline is drawn with, for the backends to build at
 * load. C89.
 *
 * A draw whose combiner has no pipeline of its own yet goes through the
 * generic one, in the state it is in. That one has to be there: a draw waits
 * for no pipeline, and one left out is a wrong picture. So the states are
 * listed here, once, for all the backends: what BlendMode.c and
 * DrawerStates.c can come to together, whatever the RDP's modes.
 * test_gliden64_states runs those over every mode there is and holds this
 * list to them, both ways: none is missing, and none is there in vain.
 *
 * They are few: a pipeline each is what a start waits for. So states that
 * draw the same are one (vkr_blend_plain, vkr_depth_plain), and neither
 * culling nor clipping in depth is among them: a device sets them beside the
 * pipeline or, with vkr_shader_config's folded, the shaders are told.
 *
 * A backend names what of a state its pipelines have in them; the rest is
 * set beside them, and the list has it once. */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum
{
   VKR_KEYS_BLEND = 1,
   VKR_KEYS_DEPTH = 2,       /* the test, its compare and the write */
   VKR_KEYS_BIAS  = 4,       /* the depth bias, which decals are drawn with */
   VKR_KEYS_RECTS = 8,       /* a rect's vertices are not a triangle's */
   VKR_KEYS_LINES = 16       /* lines are drawn as such, not as quads */
};

enum { VKR_SHAPE_TRIANGLES = 0, VKR_SHAPE_RECTS, VKR_SHAPE_LINES };

typedef struct vkr_draw_state_t
{
   uint8_t blend, src, dst;                      /* VKR_BLEND_*, of colour and alpha alike */
   uint8_t depth_test, depth_write, depth_cmp;   /* VKR_CMP_* */
   uint8_t bias;
   uint8_t shape;
} vkr_draw_state_t;

/* Blending as it is in a pipeline's key: a source that replaces is none, and
 * an image of one channel (@mono) has an alpha of one. */
void vkr_blend_plain(int mono, unsigned *on, unsigned *src, unsigned *dst, unsigned *src_a, unsigned *dst_a);
/* And the depth test: one that always passes and writes nothing is none, and
 * with none there is no write. */
void vkr_depth_plain(unsigned *test, unsigned *write, unsigned *cmp);

/* What is drawn into: a colour of the N64's four channels, or of the one its
 * 8-bit images have; with a depth buffer or without; multisampled or not. */
typedef struct vkr_draw_target_t
{
   uint8_t mono, depth, ms;
} vkr_draw_target_t;

/* Target @at of those there are, with multisampling on (@msaa) or not. 0:
 * there are no more. */
int vkr_draw_target_at(unsigned at, int msaa, vkr_draw_target_t *t);

/* State @at of those pipelines with @keys of it are drawn in, into @t:
 * VKR_DRAWS_GENERIC, or of vkr_specials, all of them rects, VKR_DRAWS_SHADOW,
 * the first one's, or VKR_DRAWS_COPIES, the others', which turn blending and
 * the depth test off. 0: there are no more. */
enum { VKR_DRAWS_GENERIC = 0, VKR_DRAWS_SHADOW, VKR_DRAWS_COPIES };
int vkr_draw_state_at(unsigned at, unsigned keys, int draws, const vkr_draw_target_t *t, vkr_draw_state_t *s);

/* The special shaders: each one's fragment shader and the vertex shader it
 * goes with. The first is the shadow map's. */
extern const unsigned char vkr_specials[][2];

#ifdef __cplusplus
}
#endif

#endif
