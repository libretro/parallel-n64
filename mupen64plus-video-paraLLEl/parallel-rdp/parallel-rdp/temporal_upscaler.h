/* Copyright (c) 2026 The RetroArch team
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef RDP_TEMPORAL_UPSCALER_H
#define RDP_TEMPORAL_UPSCALER_H

/* The geometry side of a frontend temporal upscaler: the jitter each
 * frame is drawn under and the motion vectors of what it drew.
 *
 * The RDP gets screen-space triangles and no camera. Each triangle drawn
 * into a framebuffer the VI shows is kept, unjittered, and matched with
 * the triangle of the frame shown before that was drawn under the same
 * state with the same ordinal among those; the motion vector pass draws
 * the difference: where its corners went, or, for a triangle the RSP
 * cut at the edge of the screen, whose corners are not its vertices,
 * where its texture (or shade) says each pixel was. A triangle without
 * a match, or one that went further than anything moves in a frame,
 * stands still, and is said to have no history. A rectangle is matched so
 * too, and slides; one without a signature stands still.
 *
 * Runs on the thread that processes RDP commands. */

#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

typedef struct rdp_upscaler rdp_upscaler_t;

/* A triangle as triangle setup decodes it: x 16.15 (32768 a pixel),
 * x slopes per quarter line, y in quarter lines; attributes at the
 * major edge, their change per line down it and per pixel across. */
typedef struct rdp_upscaler_triangle
{
   int32_t xh, xm, xl;
   int32_t dxhdy, dxmdy, dxldy;
   int32_t yh, ym, yl;
   int32_t attr[8];    /* r g b a s t w z */
   int32_t attr_de[8];
   int32_t attr_dx[8];
} rdp_upscaler_triangle_t;

#define RDP_UPSCALER_DEPTH_TEST     (1 << 0)
#define RDP_UPSCALER_DEPTH_WRITE    (1 << 1)
#define RDP_UPSCALER_RECT           (1 << 2)
/* Every pixel's depth is the primitive depth */
#define RDP_UPSCALER_DEPTH_CONSTANT (1 << 3)
/* Blended over what is behind it, writing no depth (particles, glows):
 * the upscaler takes this frame's color there over its history */
#define RDP_UPSCALER_TRANSLUCENT    (1 << 4)
/* Drawn on every pixel an edge touches (coverage antialiasing, fill and
 * copy cycles); without it, on the pixels whose top left corner is
 * inside */
#define RDP_UPSCALER_ANY_COVERAGE   (1 << 5)
/* Textured: s and t, over w with perspective, address its texels */
#define RDP_UPSCALER_TEXTURED       (1 << 6)
#define RDP_UPSCALER_PERSPECTIVE    (1 << 7)
/* Shaded: its colour varies over it */
#define RDP_UPSCALER_SHADED         (1 << 8)
/* it may write less than its outline: its alpha cuts pixels out */
#define RDP_UPSCALER_CUT_OUT        (1 << 9)
/* Of one given by its vertices: it reaches behind the eye, and was cut
 * there, so that corners of it are anywhere */
#define RDP_UPSCALER_NEAR_CUT       (1 << 10)
/* and it is the second of the two that made of the one before it */
#define RDP_UPSCALER_SECOND_HALF    (1 << 11)
/* Of a draw of the motion vector pass: where who wrote each pixel is
 * known, some of what is behind it may be seen through it, whether or not
 * it is a pixel's writer */
#define RDP_UPSCALER_BLENDED        (1 << 12)
/* Of one of those: behind the scene there is one colour and no more, which
 * does not say how it moves. What is seen of it there is this alone, a
 * window, a wet floor, and its motion is the pixel's before it is asked how
 * far the two are apart. */
#define RDP_UPSCALER_OVER_PLAIN     (1 << 13)
/* Of one too: it writes its depth. Most are as solid as any other, a road
 * drawn with the blender on, and are that on the pixels whose writer they
 * are; what fades away is of these too. */
#define RDP_UPSCALER_BLENDED_SOLID  (1 << 14)

/* The framebuffer the VI showed */
typedef struct rdp_upscaler_framebuffer
{
   uint32_t origin;    /* byte address of the first pixel shown */
   uint32_t stride;    /* pixels per line */
   unsigned size_log2; /* bytes per pixel, log2 */
   unsigned width;     /* native pixels shown */
   unsigned height;
   /* black beside these columns, to @shown_x1 and not with it, as the VI
    * blanks its sides; both 0: all of it is shown */
   unsigned shown_x0;
   unsigned shown_x1;
} rdp_upscaler_framebuffer_t;

/* In render pixels: where the vertex is, its depth (0 near) and how far
 * it is from where it was the frame before */
typedef struct rdp_upscaler_vertex
{
   float x, y, z;
   /* how far it moved, in render pixels, from where it is to where it
    * was, where the planes do not say */
   float motion_x, motion_y;
   /* Two attributes and w of its primitive as planes (cx, cy, c) over
    * the pass's pixels from their centre, then how far the planes of
    * the primitive it was differ: a pixel was where those give its
    * attributes over w. All zero when its primitive has none to go by. */
   float plane[18];
   /* What the renderer names its primitive where it keeps, for each
    * pixel, the primitive that last wrote it (rdp_upscaler_set_writer):
    * the name's low 16 bits and its next 8, each a whole number a float
    * holds exactly, as the motion pass's shaders take them. Both 0: it has
    * no such name. 256 more in @writer_high: it shows a picture that was
    * not in the frame before, and has no history; 512 more: it is in front
    * of the scene, and what comes out from behind it has none. And from
    * RDP_UPSCALER_FADE_SHIFT on, up to RDP_UPSCALER_FADE_LEVELS: how much of
    * another colour it is than in the frame before, whose history lags. */
   float writer_low, writer_high;
} rdp_upscaler_vertex_t;
#define RDP_UPSCALER_FADE_SHIFT  10
#define RDP_UPSCALER_FADE_LEVELS 13

/* The same of a whole primitive, for a GPU to make the vertices of: its
 * outline of six points, of which some may be one, is a fan of triangles from
 * the first (upscaler_outline.vert). A seventh of what those take. */
typedef struct rdp_upscaler_outline
{
   /* the first four points, then the last two */
   float x[4], y[4], z[4];
   float last_x[2], last_y[2], last_z[2];
   float writer_low, writer_high;
   /* rdp_upscaler_vertex_t's motion_x, then motion_y, at a point: over its
    * x, its y and 1 */
   float motion[6];
   float plane[18];
} rdp_upscaler_outline_t;

/* The vertices of an outline */
#define RDP_UPSCALER_OUTLINE_VERTICES 12

/* A run of triangles under one depth state (RDP_UPSCALER_DEPTH_*) and
 * translucency (RDP_UPSCALER_TRANSLUCENT) */
typedef struct rdp_upscaler_draw
{
   /* vertices, or outlines */
   unsigned first;
   unsigned count;
   unsigned flags;
} rdp_upscaler_draw_t;

/* The motion vector pass of a frame, valid until the next resolve */
typedef struct rdp_upscaler_geometry
{
   const rdp_upscaler_vertex_t *vertices;
   /* or these in their stead: where the GPU reads them, not to be read here */
   const rdp_upscaler_outline_t *outlines;
   const rdp_upscaler_draw_t *draws;
   /* farther than this, in render pixels, nothing is the same thing */
   float farthest;
   unsigned num_vertices;
   unsigned num_outlines;
   unsigned num_draws;
   /* Render pixels the frame's triangles were moved by, x right, y down */
   float jitter_x;
   float jitter_y;
   /* Nothing of the frames before applies */
   bool reset;
   /* The frame before again, as it was drawn */
   bool still;
   /* The colour image the frame was drawn into and, in render pixels of
    * that image, where the frame's first pixel is: for a renderer that
    * keeps each pixel's writer by the image. */
   uint32_t image_addr;
   unsigned image_x;
   unsigned image_y;
   /* the columns the framebuffer shows, in render pixels, or both 0 */
   unsigned shown_x0;
   unsigned shown_x1;
   /* Left, top, right and bottom of what the frame before had its scene in,
    * in render pixels, far off where that went as far as the picture: what
    * was past them, a black bar, is no history of the scene's */
   float view[4];
   /* and the same of this frame: rdp_upscaler_bars */
   float scene[4];
} rdp_upscaler_geometry_t;

/* A rectangle of pixels, @x1 and @y1 not with it */
typedef struct rdp_upscaler_bar
{
   int32_t x0, y0, x1, y1;
} rdp_upscaler_bar_t;

/* What is beside @scene, a rdp_upscaler_geometry_t's, of @width by @height
 * pixels: the black bars, left, top, right and bottom, those there are; how
 * many. Their depth is the nearest there is, before all else is drawn: an
 * upscaler has the pixels at an edge go as the nearest thing there does, and
 * a bar behind the scene would go along with it. */
unsigned rdp_upscaler_bars(const float *scene, unsigned width, unsigned height,
      rdp_upscaler_bar_t bars[4]);

/* What is under a frame's triangles: @v's three vertices, a triangle over
 * all of @width by @height that stands still */
void rdp_upscaler_ground(rdp_upscaler_vertex_t *v, unsigned width, unsigned height);

rdp_upscaler_t *rdp_upscaler_new(void);
void rdp_upscaler_free(rdp_upscaler_t *u);
/* At load: room for frames of @triangles, so that none is made while
 * they are drawn; a frame of more still grows it. False when out of
 * memory, with what room there is. */
bool rdp_upscaler_reserve(rdp_upscaler_t *u, unsigned triangles);

/* At each scanout. Triangles are jittered from the next frame on while
 * @enable is set; @jitter_phase frames make the sequence. */
void rdp_upscaler_configure(rdp_upscaler_t *u, bool enable,
      unsigned jitter_phase, bool reset);
bool rdp_upscaler_is_active(const rdp_upscaler_t *u);

/* @size_log2: bytes per pixel, log2; -1 for 4 and 8 bit images */
void rdp_upscaler_set_color_image(rdp_upscaler_t *u, uint32_t addr,
      uint32_t stride, int size_log2);

/* The scissor the triangles to come are drawn under, in native pixels of
 * the color image */
void rdp_upscaler_set_scissor(rdp_upscaler_t *u, float left, float top, float right, float bottom);

/* Before the triangle is drawn: keeps it and jitters @tri in place. A
 * triangle drawn into another image laid out like the framebuffer (a
 * z-buffer written as a color image) is jittered with the frame and not
 * kept. @signature tells triangles drawn alike apart from others
 * (rdp_upscaler_hash); @prim_z is in the attributes' z units. */
void rdp_upscaler_triangle(rdp_upscaler_t *u, rdp_upscaler_triangle_t *tri,
      uint64_t signature, unsigned flags, int32_t prim_z, unsigned scale);
/* After the triangle or rectangle just given was drawn: what the
 * renderer names it where it keeps each pixel's last writer, or 0. A
 * primitive that covers a pixel it did not write (a texel cut out by its
 * alpha, a pixel that failed a test) then leaves that pixel's motion and
 * depth to the one that did. */
void rdp_upscaler_set_writer(rdp_upscaler_t *u, uint32_t writer);
/* The rectangle just given is blended over what is behind it, which may be
 * seen through it; @flat: it has no picture of its own. */
void rdp_upscaler_set_blended(rdp_upscaler_t *u, bool flat);
/* Corners in 10.2 fixed point, as the command has them; @signature as
 * rdp_upscaler_rectangle_corners has it */
void rdp_upscaler_rectangle(rdp_upscaler_t *u, uint32_t xh, uint32_t yh,
      uint32_t xl, uint32_t yl, uint64_t signature);

/* For a renderer that has a triangle's vertices rather than its edges
 * (a high-level one, which transforms them itself):
 *
 * The jitter the triangles drawn into the color image now are to be
 * moved by, in render pixels, x right, y down: false, and none, when the
 * image is not one the VI shows. */
bool rdp_upscaler_draw_jitter(rdp_upscaler_t *u, float *jitter_x, float *jitter_y);
/* Keeps a triangle drawn into the color image: its three vertices, x and
 * y in native pixels of that image (y down), z its depth, 0 near to 1;
 * drawn on the pixels whose centre is inside, as a GPU fills it.
 * @planes, or NULL: over those pixels, as c + cx x + cy y each, the
 * weights of its second and third vertex over w, then 1 over w: what
 * tells where each pixel of it was through perspective, and off the
 * screen, where a triangle cut at the near plane has no vertex. Given
 * for the triangle before it was cut, with its vertices in the order
 * they come in every frame. @texels: what its vertices have of the
 * texture, as one number, the same every frame; it tells those of a
 * signature apart. */
void rdp_upscaler_triangle_vertices(rdp_upscaler_t *u, const float *xyz,
      const double *planes, uint64_t signature, uint32_t texels, unsigned flags);
/* What those given from here on have in common with others that show another
 * picture: their signature without it; 0: nothing is known of it. A sprite
 * that turns, or that the game has in two places in memory in turns, comes
 * with a picture the frame before had not, and is found by this. */
void rdp_upscaler_set_kind(rdp_upscaler_t *u, uint64_t kind);

/* The constant colours those given from here on are drawn with: a thing that
 * fades, or flashes, stays where it is and is another colour every frame.
 * @combine: the two words of the combiner's command, @two_cycles: it runs
 * both of its cycles; what it does not take of @prim and @env, r g b a from
 * the highest byte, does not count. */
void rdp_upscaler_set_colors(rdp_upscaler_t *u, const uint32_t *combine, bool two_cycles, uint32_t prim, uint32_t env);
/* And the shade at the three vertices of the triangle given next, as r g b a
 * from the highest byte each, of one given by its vertices (the RDP's have
 * it in their attributes): a thing that light falls on as it goes past is
 * another colour too. For that one alone. */
void rdp_upscaler_set_shade(rdp_upscaler_t *u, const uint32_t *shade);

/* What the triangle just given shows: a sky is drawn on the same corners
 * every frame and moves within them, water slides on its own. */
typedef struct rdp_upscaler_texture
{
   /* s, t at each vertex of one given by its vertices; for one of the
    * RDP's NULL: its attributes have them */
   const float *st;
   /* where in it the picture starts, and after how much it repeats, or 0:
    * in the units of @st, or the RDP's of s and t over w (of s and t,
    * without perspective) */
   double start[2];
   double period[2];
   /* another picture is mixed with it, which may go elsewhere: where that
    * starts and how often it repeats, in the same units */
   bool mixed;
   double other_start[2];
   double other_period[2];
} rdp_upscaler_texture_t;
void rdp_upscaler_set_texture(rdp_upscaler_t *u, const rdp_upscaler_texture_t *texture);
/* A triangle that is not drawn, as it faces away: it has its place in the
 * order of those drawn alike, by which each is found again. @xyz and
 * @texels as rdp_upscaler_triangle_vertices has them, by which it is itself
 * when it turns to face; NULL where it is not known. */
void rdp_upscaler_triangle_culled(rdp_upscaler_t *u, const float *xyz,
      uint64_t signature, uint32_t texels);
/* A rectangle by its corners in native pixels. @signature: rectangles
 * that show the same thing at the same size, wherever they are; 0 for one
 * that stands still. Drawn after everything depth has a say in, and with a
 * writer's name, it is in front of the scene. */
void rdp_upscaler_rectangle_corners(rdp_upscaler_t *u, float x0, float y0,
      float x1, float y1, uint64_t signature);
/* One that shows a part of a picture: @image, what those that show the same
 * picture have in common, whatever the part and its size on the screen, or
 * 0, and @window, the picture's coordinates at x0, y0, x1 and y1. One with
 * no other of its @signature went where what it shows did: a sprite the
 * camera draws near to, a strip the edge of the screen cuts. */
void rdp_upscaler_rectangle_image(rdp_upscaler_t *u, float x0, float y0,
      float x1, float y1, uint64_t signature, uint64_t image,
      const float *window);

/* At a scanout of @fb rendered at @scale times the native size. With
 * @outlines_of it is outlines, written to what that gives for as many, once
 * each and in order, as what the GPU reads is best written; NULL from it:
 * there are none. Without, it is vertices, the upscaler's own. */
typedef rdp_upscaler_outline_t *(*rdp_upscaler_outlines_fn)(void *ctx, unsigned count);
void rdp_upscaler_resolve_into(rdp_upscaler_t *u,
      const rdp_upscaler_framebuffer_t *fb, unsigned scale,
      rdp_upscaler_outlines_fn outlines_of, void *ctx,
      rdp_upscaler_geometry_t *out);
/* In place of the resolve, for a frame that is not to be shown (run-ahead):
 * the next one shown goes on from the last that was. */
void rdp_upscaler_pass_over(rdp_upscaler_t *u, const rdp_upscaler_framebuffer_t *fb);
/* While set, what is drawn is no part of a frame: what a renderer puts in a
 * framebuffer that is not to be shown, the game having drawn nothing. */
void rdp_upscaler_ignore(rdp_upscaler_t *u, bool ignore);
/* A state was saved, at @state, which only names it; and one loaded to go on
 * from where the game was, where the picture shown last stays the frame
 * before. Any other load is a reset (rdp_upscaler_configure). @loaded: where
 * the renderer's last texture came from, if that is in its signatures: as it
 * was at the one, back at the other, where that state is known; or NULL. */
void rdp_upscaler_state_saved(rdp_upscaler_t *u, const void *state, uint32_t loaded);
void rdp_upscaler_state_loaded(rdp_upscaler_t *u, const void *state, uint32_t *loaded);
/* What was drawn of @fb so far, as a number that never comes back once
 * more is: the frame it was last drawn in, and what was drawn over it by
 * another name. To be asked for each frame shown, before its resolve. */
uint64_t rdp_upscaler_drawn(rdp_upscaler_t *u, const rdp_upscaler_framebuffer_t *fb);
void rdp_upscaler_resolve(rdp_upscaler_t *u,
      const rdp_upscaler_framebuffer_t *fb, unsigned scale,
      rdp_upscaler_geometry_t *out);

/* What the frontend's upscaler asks of a frame, in render pixels: the
 * width it wants, and the sizes it takes */
typedef struct rdp_upscaler_range
{
   unsigned want_width;
   unsigned min_width, min_height;
   unsigned max_width, max_height;
} rdp_upscaler_range_t;

/* The factor (1, 2, 4, 8) to draw frames of @w x @h native pixels at for
 * @range: the one of those fitting whose width is nearest the wanted
 * one, the larger on a tie; 0 when none fits. @current, chosen for
 * frames of @current_w x @current_h, stands while it fits, unless frames
 * of another size have a larger factor nearer the wanted width: a game
 * entered from a wide menu is not left at the factor the menu needed */
unsigned rdp_upscaler_factor(const rdp_upscaler_range_t *range,
      unsigned w, unsigned h, unsigned current,
      unsigned current_w, unsigned current_h);

/* Folds @word into the signature @h; start from rdp_upscaler_hash_init() */
uint64_t rdp_upscaler_hash_init(void);
uint64_t rdp_upscaler_hash(uint64_t h, uint32_t word);

RETRO_END_DECLS

#endif
