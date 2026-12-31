/* The D3D renderers' own shaders, as SPIR-V for spv_dxbc.c: what Vulkan
 * does with blit, resolve and clear commands, D3D does by drawing a rect.
 * C89.
 *
 * The rect's vertices are vkr_rect_vertex: the position as drawn (no GL
 * depth range: z is the depth written), and four floats the fragment
 * shader is given as they are: texture coordinates, texel coordinates or
 * a colour. */

#include <stddef.h>

#include "dx_quads.h"
#include "vk_shaders.h"

static uint32_t declare_sampler(spv_module *m, int ms, uint32_t binding)
{
   uint32_t id = spv_global(m, spv_sampled_image(m, 0, ms), SPV_UNIFORM_CONSTANT);
   spv_decorate1(m, id, SPV_DEC_SET, 0);
   spv_decorate1(m, id, SPV_DEC_BINDING, binding);
   return id;
}

static spv_v load_input(spv_module *m, spv_v in)
{
   spv_var v;
   v.id = in.id;
   v.t  = in.t;
   return spv_load(m, v);
}

const uint32_t *dxq_write(spv_module *m, int kind, unsigned samples, unsigned *count)
{
   if (kind == DXQ_VS)
   {
      spv_var pos, out;
      spv_v a_pos, a_st0, a_st1, st0, st1;
      spv_begin(m, SPV_STAGE_VERTEX);
      pos   = spv_builtin_out(m, T_F4, SPV_BUILTIN_POSITION);
      a_pos = spv_input(m, T_F4, 0);
      a_st0 = spv_input(m, T_F2, 1);
      a_st1 = spv_input(m, T_F2, 2);
      out   = spv_output(m, T_F4, 0);
      spv_begin_main(m);
      st0 = load_input(m, a_st0);
      st1 = load_input(m, a_st1);
      spv_store(m, out, spv_vec4(m, spv_x(m, st0, 0), spv_x(m, st0, 1), spv_x(m, st1, 0), spv_x(m, st1, 1)));
      spv_store(m, pos, load_input(m, a_pos));
      spv_end_main(m);
      return spv_finish(m, count);
   }

   spv_begin(m, SPV_STAGE_FRAGMENT);
   {
      spv_v    in = spv_input(m, T_F4, 0);
      spv_v    fc, v;
      spv_var  color, depth;
      uint32_t tex;
      unsigned k;

      color.id = depth.id = 0;
      color.t  = depth.t  = 0;
      switch (kind)
      {
         case DXQ_FS_COPY:
            tex   = declare_sampler(m, 0, VKR_BIND_TEX0);
            color = spv_output(m, T_F4, 0);
            spv_begin_main(m);
            spv_store(m, color, spv_sample(m, spv_load_sampler(m, tex, spv_sampled_image(m, 0, 0)),
                     spv_xy(m, load_input(m, in))));
            break;
         case DXQ_FS_DEPTH_COPY:
            tex   = declare_sampler(m, 0, VKR_BIND_TEX0);
            depth = spv_builtin_out(m, T_F1, SPV_BUILTIN_FRAGDEPTH);
            spv_mode(m, SPV_MODE_DEPTH_REPLACING);
            spv_begin_main(m);
            v = spv_sample(m, spv_load_sampler(m, tex, spv_sampled_image(m, 0, 0)), spv_xy(m, load_input(m, in)));
            spv_store(m, depth, spv_x(m, v, 0));
            break;
         case DXQ_FS_DEPTH_RESOLVE:
            /* sample zero, as Vulkan's depth resolve takes it */
            tex   = declare_sampler(m, 1, VKR_BIND_MS0);
            fc    = spv_builtin_in(m, T_F4, SPV_BUILTIN_FRAGCOORD);
            depth = spv_builtin_out(m, T_F1, SPV_BUILTIN_FRAGDEPTH);
            spv_mode(m, SPV_MODE_DEPTH_REPLACING);
            spv_begin_main(m);
            v = spv_fetch_ms(m, spv_load_sampler(m, tex, spv_sampled_image(m, 0, 1)),
                  spv_to_int(m, spv_xy(m, load_input(m, fc))), 0);
            spv_store(m, depth, spv_x(m, v, 0));
            break;
         case DXQ_FS_COLOR_RESOLVE:
         {
            /* the samples' average at the source texel the rect gives */
            uint32_t s;
            spv_v at, sum;
            tex   = declare_sampler(m, 1, VKR_BIND_MS0);
            color = spv_output(m, T_F4, 0);
            spv_begin_main(m);
            s   = spv_load_sampler(m, tex, spv_sampled_image(m, 0, 1));
            at  = spv_to_int(m, spv_xy(m, load_input(m, in)));
            sum = spv_fetch_ms(m, s, at, 0);
            if (samples < 1)
               samples = 1;
            for (k = 1; k < samples; k++)
               sum = spv_add(m, sum, spv_fetch_ms(m, s, at, (int32_t)k));
            spv_store(m, color, spv_mul(m, sum, spv_f(m, 1.f / (float)samples)));
            break;
         }
         case DXQ_FS_CLEAR:
         default:
            color = spv_output(m, T_F4, 0);
            spv_begin_main(m);
            spv_store(m, color, load_input(m, in));
            break;
      }
   }
   spv_end_main(m);
   return spv_finish(m, count);
}

/* ---- the temporal upscaler's motion pass ---- */

/* The mask's highest levels, of 255: what is new, and, odd for being of this
 * one frame, what has no history. FSR takes the mask as its reactive one,
 * which is to end at 0.9: at 1 it shows this frame alone, whose edges the
 * jitter moves, and what stands still there shimmers. */
#define MOTION_NEW        230.f
#define MOTION_NO_HISTORY 231.f
/* how much has to be mixed over a pixel for the frame before's mask to be told
 * of as less (upscaler_motion.h) */
#define MOTION_MIXED      0.1f
/* and what a level of a thing that fades has of it (rdp_upscaler_vertex_t) */
#define MOTION_FADE       14.f

enum { MP_INV_RESOLUTION = 0, MP_TRANSLUCENT, MP_ORIGIN, MP_FARTHEST, MP_BEFORE, MP_VIEW, MP_COUNT };

static uint32_t declare_motion_push(spv_module *m)
{
   uint32_t members[MP_COUNT];
   uint32_t block;
   members[MP_INV_RESOLUTION] = spv_type(m, T_F2);
   members[MP_TRANSLUCENT]    = spv_type(m, T_F1);
   members[MP_ORIGIN]         = spv_type(m, T_F2);
   members[MP_FARTHEST]       = spv_type(m, T_F1);
   members[MP_BEFORE]         = spv_type(m, T_F1);
   members[MP_VIEW]           = spv_type(m, T_F4);
   block = spv_struct(m, members, MP_COUNT);
   spv_decorate(m, block, SPV_DEC_BLOCK);
   spv_member_decorate(m, block, MP_INV_RESOLUTION, SPV_DEC_OFFSET, (uint32_t)offsetof(dxq_motion_push, inv_resolution));
   spv_member_decorate(m, block, MP_TRANSLUCENT, SPV_DEC_OFFSET, (uint32_t)offsetof(dxq_motion_push, translucent));
   spv_member_decorate(m, block, MP_ORIGIN, SPV_DEC_OFFSET, (uint32_t)offsetof(dxq_motion_push, origin));
   spv_member_decorate(m, block, MP_FARTHEST, SPV_DEC_OFFSET, (uint32_t)offsetof(dxq_motion_push, farthest));
   spv_member_decorate(m, block, MP_BEFORE, SPV_DEC_OFFSET, (uint32_t)offsetof(dxq_motion_push, before));
   spv_member_decorate(m, block, MP_VIEW, SPV_DEC_OFFSET, (uint32_t)offsetof(dxq_motion_push, view));
   return spv_global(m, block, SPV_PUSH_CONSTANT);
}

/* Whether @at is in what the frame before had its scene in */
static spv_c motion_in_view(spv_module *m, uint32_t push, spv_v at)
{
   const spv_v view = spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_VIEW, T_F4);
   const spv_v x    = spv_x(m, at, 0), y = spv_x(m, at, 1);
   return spv_and(m,
         spv_and(m, spv_cond(spv_ge(m, x, spv_x(m, view, 0))), spv_cond(spv_ge(m, y, spv_x(m, view, 1)))),
         spv_and(m, spv_cond(spv_le(m, x, spv_x(m, view, 2))), spv_cond(spv_le(m, y, spv_x(m, view, 3)))));
}

/* Whether what the frame before had there was nearer than @z, by a
 * twentieth, or in front of the scene where @front, NULL for wherever that
 * is (upscaler_uncovered.h) */
static spv_c motion_nearer(spv_module *m, uint32_t push, uint32_t depths, spv_v at, float dx, float dy, spv_v z,
      const spv_c *front)
{
   spv_v size  = spv_div(m, spv_vec(m, T_F2, 1.f, 1.f, 0.f, 0.f),
         spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_INV_RESOLUTION, T_F2));
   spv_v there = spv_min(m, spv_max(m, spv_add(m, at, spv_vec(m, T_F2, dx, dy, 0.f, 0.f)),
            spv_vec(m, T_F2, 0.5f, 0.5f, 0.f, 0.f)), spv_sub(m, size, spv_vec(m, T_F2, 0.5f, 0.5f, 0.f, 0.f)));
   spv_v depth = spv_x(m, spv_fetch(m, spv_load_sampler(m, depths, spv_sampled_image(m, 0, 0)),
            spv_to_int(m, there)), 0);
   spv_c nearer = spv_cond(spv_gt(m, spv_sub(m, spv_f(m, 1.f), depth),
            spv_add(m, spv_mul(m, spv_sub(m, spv_f(m, 1.f), z), spv_f(m, 1.05f)), spv_f(m, 0.00002f))));
   spv_c scene  = spv_cond(spv_gt(m, depth, spv_f(m, 0.f)));
   if (!front)
      return spv_not(m, spv_and(m, spv_not(m, nearer), scene));
   return spv_or(m, spv_and(m, scene, nearer), spv_and(m, spv_not(m, scene), *front));
}

/* @out whole where what the frame before had @was hid this: its history is of
 * that. By the edge of what stands still a pixel is one and the other in
 * turns, as the frames are jittered: there it has to have been well behind,
 * or between that and what is in front of the scene. */
static void motion_uncovered(spv_module *m, uint32_t push, uint32_t depths, spv_v was, spv_v z, spv_v front,
      spv_v moved, spv_var out)
{
   spv_if_t hid, still;
   spv_var  whole = spv_local(m, T_F1);
   /* (what moves came out from what is in front of the scene as well, if it
    * is not there itself) */
   const spv_c moves = spv_and(m, spv_cond(spv_ge(m, spv_max(m, spv_x(m, moved, 0), spv_x(m, moved, 1)), spv_f(m, 0.5f))),
         spv_cond(spv_gt(m, z, spv_f(m, 0.f))));
   if (spv_if(m, &hid, spv_and(m, spv_cond(spv_lt(m, front, spv_f(m, 0.5f))),
               motion_nearer(m, push, depths, was, 0.f, 0.f, z, &moves))))
   {
      spv_store(m, whole, spv_f(m, MOTION_NO_HISTORY / 255.f));
      if (spv_if(m, &still, spv_cond(spv_lt(m, spv_max(m, spv_x(m, moved, 0), spv_x(m, moved, 1)), spv_f(m, 0.5f)))))
      {
         spv_if_t beside;
         if (spv_if(m, &beside, spv_not(m, spv_and(m,
                        spv_and(m, motion_nearer(m, push, depths, was, 1.f, 0.f, z, NULL),
                           motion_nearer(m, push, depths, was, -1.f, 0.f, z, NULL)),
                        spv_and(m, motion_nearer(m, push, depths, was, 0.f, 1.f, z, NULL),
                           motion_nearer(m, push, depths, was, 0.f, -1.f, z, NULL))))))
            spv_store(m, whole, spv_f(m, 0.f));
         spv_endif(m, &beside);
      }
      spv_endif(m, &still);
      spv_store(m, out, spv_max(m, spv_load(m, out), spv_load(m, whole)));
   }
   spv_endif(m, &hid);
}

/* A level of the mask as it is told of where something is mixed over the pixel
 * in this frame too: a quarter less, even, and 0 for what is odd
 * (upscaler_less) */
static spv_v motion_less(spv_module *m, spv_v level)
{
   spv_v odd  = spv_sub(m, level, spv_mul(m, spv_floor(m, spv_mul(m, level, spv_f(m, 0.5f))), spv_f(m, 2.f)));
   spv_v less = spv_mul(m, spv_floor(m, spv_mul(m, level, spv_f(m, 0.375f))), spv_f(m, 2.f));
   return spv_mul(m, spv_mul(m, less, spv_sub(m, spv_f(m, 1.f), odd)), spv_step(m, spv_f(m, 3.5f), less));
}

/* DXQ_MOTION_BESIDE_FS */
static const uint32_t *motion_beside(spv_module *m, unsigned *count)
{
   static const int around[8][2] = { { 1, 0 }, { 0, 1 }, { 0, -1 }, { -1, 0 }, { -1, 1 }, { 1, 1 }, { -1, -1 }, { 1, -1 } };
   uint32_t steps, depths, motions, push;
   spv_v    fc, half, size, here, depth;
   spv_var  out, nearest, whose;
   spv_if_t nearer;
   unsigned k;

   spv_begin(m, SPV_STAGE_FRAGMENT);
   fc      = spv_builtin_in(m, T_F4, SPV_BUILTIN_FRAGCOORD);
   out     = spv_output(m, T_F1, 0);
   push    = declare_motion_push(m);
   steps   = declare_sampler(m, 0, VKR_BIND_TEX0);
   motions = declare_sampler(m, 0, VKR_BIND_TEX1);
   depths  = declare_sampler(m, 0, VKR_BIND_NOISE);
   spv_begin_main(m);
   nearest = spv_local(m, T_F1);
   whose   = spv_local(m, T_F2);
   half    = spv_vec(m, T_F2, 0.5f, 0.5f, 0.f, 0.f);
   size    = spv_div(m, spv_vec(m, T_F2, 1.f, 1.f, 0.f, 0.f),
         spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_INV_RESOLUTION, T_F2));
   here    = spv_xy(m, load_input(m, fc));
   depth   = spv_x(m, spv_fetch(m, spv_load_sampler(m, steps, spv_sampled_image(m, 0, 0)), spv_to_int(m, here)), 0);
   spv_store(m, out, spv_f(m, 0.f));
   spv_store(m, nearest, depth);
   spv_store(m, whose, here);
   for (k = 0; k < 8; k++)
   {
      spv_if_t less;
      spv_v at = spv_min(m, spv_max(m, spv_add(m, here, spv_vec(m, T_F2, (float)around[k][0], (float)around[k][1], 0.f, 0.f)),
               half), spv_sub(m, size, half));
      spv_v is = spv_x(m, spv_fetch(m, spv_load_sampler(m, steps, spv_sampled_image(m, 0, 0)), spv_to_int(m, at)), 0);
      if (spv_if(m, &less, spv_cond(spv_lt(m, is, spv_load(m, nearest)))))
      {
         spv_store(m, nearest, is);
         spv_store(m, whose, at);
      }
      spv_endif(m, &less);
   }
   if (spv_if(m, &nearer, spv_cond(spv_lt(m, spv_load(m, nearest), depth))))
   {
      spv_if_t other;
      spv_v moved = spv_xy(m, spv_fetch(m, spv_load_sampler(m, motions, spv_sampled_image(m, 0, 0)),
               spv_to_int(m, spv_load(m, whose))));
      spv_v own   = spv_xy(m, spv_fetch(m, spv_load_sampler(m, motions, spv_sampled_image(m, 0, 0)), spv_to_int(m, here)));
      spv_v apart = spv_abs(m, spv_sub(m, moved, own));
      spv_v mine  = spv_add(m, here, own);
      spv_v was   = spv_add(m, here, moved);
      spv_v x     = spv_x(m, was, 0), y = spv_x(m, was, 1);
      if (spv_if(m, &other, spv_and(m,
                  spv_cond(spv_ge(m, spv_max(m, spv_x(m, apart, 0), spv_x(m, apart, 1)), spv_f(m, 0.5f))),
                  spv_and(m, spv_and(m, spv_cond(spv_ge(m, x, spv_f(m, 0.f))), spv_cond(spv_ge(m, y, spv_f(m, 0.f)))),
                     spv_and(m, spv_cond(spv_lt(m, x, spv_x(m, size, 0))), spv_cond(spv_lt(m, y, spv_x(m, size, 1))))))))
      {
         /* 1 less the depth is as one over how far it is: farther apart than
          * a step, where this pixel was itself, for the view may go on by more
          * in a frame (or as it is, where that was off the image) */
         spv_if_t farther, seen;
         spv_v    now;
         spv_var  far_ = spv_local(m, T_F1);
         spv_store(m, far_, depth);
         if (spv_if(m, &seen, spv_and(m,
                     spv_and(m, spv_cond(spv_ge(m, spv_x(m, mine, 0), spv_f(m, 0.f))), spv_cond(spv_ge(m, spv_x(m, mine, 1), spv_f(m, 0.f)))),
                     spv_and(m, spv_cond(spv_lt(m, spv_x(m, mine, 0), spv_x(m, size, 0))), spv_cond(spv_lt(m, spv_x(m, mine, 1), spv_x(m, size, 1)))))))
         {
            /* (another thing's, at half that again, is not its own) */
            spv_if_t same;
            spv_v had = spv_x(m, spv_fetch(m, spv_load_sampler(m, depths, spv_sampled_image(m, 0, 0)), spv_to_int(m, mine)), 0);
            spv_v p   = spv_sub(m, spv_f(m, 1.f), depth);
            spv_v q   = spv_sub(m, spv_f(m, 1.f), had);
            if (spv_if(m, &same, spv_cond(spv_lt(m, spv_max(m, p, q), spv_mul(m, spv_min(m, p, q), spv_f(m, 1.5f))))))
               spv_store(m, far_, had);
            spv_endif(m, &same);
         }
         spv_endif(m, &seen);
         now = spv_sub(m, spv_f(m, 1.f), spv_load(m, far_));
         {
            spv_v then = spv_sub(m, spv_f(m, 1.f), spv_x(m, spv_fetch(m,
                           spv_load_sampler(m, depths, spv_sampled_image(m, 0, 0)), spv_to_int(m, was)), 0));
            if (spv_if(m, &farther, spv_and(m, spv_cond(spv_lt(m, then, spv_f(m, 1.f))),
                        spv_cond(spv_gt(m, spv_max(m, now, then),
                              spv_add(m, spv_mul(m, spv_min(m, now, then), spv_f(m, 1.1f)), spv_f(m, 0.00002f)))))))
               spv_store(m, out, spv_f(m, MOTION_NO_HISTORY / 255.f));
            spv_endif(m, &farther);
         }
      }
      spv_endif(m, &other);
   }
   spv_endif(m, &nearer);
   spv_end_main(m);
   return spv_finish(m, count);
}

const uint32_t *dxq_write_motion(spv_module *m, int kind, unsigned *count)
{
   const int seen   = kind == DXQ_MOTION_SEEN_FS;
   const int writer = kind == DXQ_MOTION_WRITER_VS || kind == DXQ_MOTION_WRITER_FS || seen;
   spv_v    plane[6];
   uint32_t push;
   unsigned k;

   if (kind == DXQ_MOTION_BESIDE_FS)
      return motion_beside(m, count);
   if (kind == DXQ_MOTION_STEPS_FS)
   {
      uint32_t depth;
      spv_v    fc, away, step;
      spv_var  out;
      spv_begin(m, SPV_STAGE_FRAGMENT);
      fc    = spv_builtin_in(m, T_F4, SPV_BUILTIN_FRAGCOORD);
      out   = spv_output(m, T_F1, 0);
      depth = declare_sampler(m, 0, VKR_BIND_TEX0);
      spv_begin_main(m);
      /* 1 less the depth is as one over how far it is */
      away = spv_sub(m, spv_f(m, 1.f), spv_x(m, spv_fetch(m, spv_load_sampler(m, depth, spv_sampled_image(m, 0, 0)),
                  spv_to_int(m, spv_xy(m, load_input(m, fc)))), 0));
      step = spv_floor(m, spv_add(m, spv_mul(m, spv_log2(m, spv_max(m, away, spv_f(m, 1e-7f))), spv_f(m, 16.f)),
               spv_f(m, 0.5f)));
      step = spv_pow(m, spv_f(m, 2.f), spv_mul(m, step, spv_f(m, 1.f / 16.f)));
      /* (what is as far as can be stays there) */
      spv_store(m, out, spv_sub(m, spv_f(m, 1.f), spv_mul(m, step, spv_step(m, spv_f(m, 2e-7f), away))));
      spv_end_main(m);
      return spv_finish(m, count);
   }

   if (kind != DXQ_MOTION_FS && kind != DXQ_MOTION_WRITER_FS && !seen)
   {
      spv_var pos, motion, out[6], name;
      spv_v a_pos, a_motion, a_name, at, ndc, z;
      spv_begin(m, SPV_STAGE_VERTEX);
      pos      = spv_builtin_out(m, T_F4, SPV_BUILTIN_POSITION);
      a_pos    = spv_input(m, T_F3, 0);
      a_motion = spv_input(m, T_F2, 1);
      motion   = spv_output(m, T_F2, 0);
      for (k = 0; k < 6; k++)
      {
         plane[k] = spv_input(m, T_F3, 2 + k);
         out[k]   = spv_output(m, T_F3, 1 + k);
         spv_decorate(m, out[k].id, SPV_DEC_FLAT);
      }
      a_name.id = name.id = 0;
      if (kind != DXQ_MOTION_VS)
         a_name = spv_input(m, T_F2, 8);
      if (writer)
      {
         name = spv_output(m, T_F1, 7);
         spv_decorate(m, name.id, SPV_DEC_FLAT);
      }
      push = declare_motion_push(m);
      spv_begin_main(m);
      /* where it was drawn, in pixels of the pass's size */
      at  = load_input(m, a_pos);
      ndc = spv_sub(m, spv_mul(m, spv_mul(m, spv_xy(m, at),
                     spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_INV_RESOLUTION, T_F2)),
               spv_vec(m, T_F2, 2.f, 2.f, 0.f, 0.f)), spv_vec(m, T_F2, 1.f, 1.f, 0.f, 0.f));
      z = spv_x(m, at, 2);
      if (kind != DXQ_MOTION_VS)
      {
         /* its name's high half, and in that whether it is new and whether
          * it is in front of the scene */
         spv_v high  = spv_x(m, load_input(m, a_name), 1);
         spv_v fresh = spv_floor(m, spv_mul(m, high, spv_f(m, 1.f / DXQ_FRESH)));
         /* (all of it at one point: nothing is drawn of it. Not past the far
          * plane, where its depth would be held to that) */
         if (kind == DXQ_MOTION_SOLID_VS)
         {
            const spv_v left = spv_sub(m, spv_f(m, 1.f), spv_step(m, spv_f(m, 0.5f),
                     spv_sub(m, high, spv_mul(m, fresh, spv_f(m, DXQ_FRESH)))));
            ndc = spv_mul(m, ndc, spv_vec2(m, left, left));
         }
         else
            spv_store(m, name, spv_add(m, spv_x(m, load_input(m, a_name), 0),
                     spv_mul(m, fresh, spv_f(m, 65536.f))));
      }
      spv_store(m, pos, spv_vec4(m, spv_x(m, ndc, 0), spv_x(m, ndc, 1), z, spv_f(m, 1.f)));
      spv_store(m, motion, load_input(m, a_motion));
      for (k = 0; k < 6; k++)
         spv_store(m, out[k], load_input(m, plane[k]));
      spv_end_main(m);
      return spv_finish(m, count);
   }

   spv_begin(m, SPV_STAGE_FRAGMENT);
   {
      spv_v    in_motion = spv_input(m, T_F2, 0);
      spv_v    fc, a0, a1, aw, d0, d1, dw, x, w, farthest;
      spv_var  frag_motion, frag_translucent, motion, was_near;
      spv_if_t has_planes, has_w, has_det, near_enough, other;
      spv_v    in_name, mask, fresh, front, whole, fade, slope;
      spv_v    over_it;               /* 1 where something is mixed over what the pixel is of */
      spv_v    own_of;                /* 1 where it is the pixel's writer */
      spv_v    was_at;                /* the depth it had in the frame before, a pixel nearer */
      uint32_t names = 0, behind = 0; /* or the mask of the frame before */
      uint32_t depths = 0;            /* and its depth */
      uint32_t masks = 0;             /* and its mask, where @behind is the motion */

      in_name.id = 0;
      in_name.t  = T_F1;
      fresh.id   = 0;
      fresh.t    = T_F1;
      front      = fresh;
      whole      = fresh;
      fade       = fresh;
      was_at     = fresh;
      slope      = fresh;
      frag_motion.id = 0;
      for (k = 0; k < 6; k++)
      {
         plane[k] = spv_input(m, T_F3, 1 + k);
         spv_decorate(m, plane[k].id, SPV_DEC_FLAT);
      }
      fc               = spv_builtin_in(m, T_F4, SPV_BUILTIN_FRAGCOORD);
      if (!seen)
         frag_motion   = spv_output(m, T_F2, 0);
      frag_translucent = spv_output(m, T_F1, seen ? 0 : 1);
      push             = declare_motion_push(m);
      if (writer)
      {
         in_name = spv_input(m, T_F1, 7);
         spv_decorate(m, in_name.id, SPV_DEC_FLAT);
         names = declare_sampler(m, 0, VKR_BIND_TEX0);
         behind = declare_sampler(m, 0, VKR_BIND_TEX1);
         depths = declare_sampler(m, 0, VKR_BIND_NOISE);
         if (seen)
            masks = declare_sampler(m, 0, VKR_BIND_ZLUT);
      }
      spv_begin_main(m);
      if (writer)
      {
         /* (the framebuffer's rows are the window's) */
         spv_v got  = spv_fetch(m, spv_load_sampler(m, names, spv_sampled_image(m, 0, 0)),
               spv_to_int(m, spv_xy(m, load_input(m, fc))));
         spv_v have = spv_add(m, spv_floor(m, spv_add(m, spv_mul(m, spv_x(m, got, 0), spv_f(m, 255.f)), spv_f(m, 0.5f))),
               spv_mul(m, spv_floor(m, spv_add(m, spv_mul(m, spv_x(m, got, 1), spv_f(m, 255.f)), spv_f(m, 0.5f))), spv_f(m, 256.f)));
         spv_v full  = load_input(m, in_name);
         spv_v own, blue = spv_x(m, got, 2);
         spv_c over, translucent, is_own, draws;
         /* (how far the depth goes on in a pixel: upscaler_uncovered.h) */
         slope = spv_fwidth(m, spv_x(m, load_input(m, fc), 2));
         fresh = spv_floor(m, spv_mul(m, full, spv_f(m, 1.f / 65536.f)));
         own   = spv_sub(m, full, spv_mul(m, fresh, spv_f(m, 65536.f)));
         fade  = spv_floor(m, spv_mul(m, fresh, spv_f(m, 0.25f)));
         fresh = spv_sub(m, fresh, spv_mul(m, fade, spv_f(m, 4.f)));
         fade  = spv_mul(m, fade, spv_f(m, MOTION_FADE / 255.f));
         front = spv_floor(m, spv_mul(m, fresh, spv_f(m, 0.5f)));
         fresh = spv_sub(m, fresh, spv_mul(m, front, spv_f(m, 2.f)));
         /* (and seen of what is not the pixel's writer) */
         over = spv_and(m, spv_cond(spv_lt(m, have, spv_f(m, 0.5f))),
               spv_cond(spv_gt(m, blue, spv_f(m, 0.5f))));
         translucent = spv_cond(spv_gt(m, spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_TRANSLUCENT, T_F1), spv_f(m, 0.5f)));
         is_own = spv_and(m, spv_cond(spv_lt(m, spv_abs(m, spv_sub(m, own, have)), spv_f(m, 0.5f))),
               spv_cond(spv_gt(m, own, spv_f(m, 0.5f))));
         if (seen)
         {
            /* (the pixel's writer, new: all of it is) */
            mask = spv_max(m, blue, spv_mul(m, fresh, spv_step(m, spv_abs(m, spv_sub(m, own, have)), spv_f(m, 0.5f))));
            /* (and as much of its writer's as that fades) */
            fade = spv_mul(m, fade, spv_max(m, blue, spv_step(m, spv_abs(m, spv_sub(m, own, have)), spv_f(m, 0.5f))));
            own_of = spv_step(m, spv_abs(m, spv_sub(m, own, have)), spv_f(m, 0.5f));
            /* 1 for the pixel's writer where there is a frame before */
            whole = spv_mul(m, spv_step(m, spv_abs(m, spv_sub(m, own, have)), spv_f(m, 0.5f)),
                  spv_step(m, spv_f(m, 0.5f), spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_BEFORE, T_F1)));
            /* (one that writes its depth was asked for that among the solid
             * ones, by its depth: here it may be a part of it that is behind
             * the one seen, by the same name) */
            whole = spv_mul(m, whole, spv_step(m, spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_TRANSLUCENT, T_F1), spv_f(m, 0.5f)));
            /* most are hidden, or whole (a frame shown again has its mask) */
            if (spv_if(m, &other, spv_cond(spv_lt(m, spv_add(m, spv_add(m, spv_max(m, mask, fade), whole), spv_step(m, spv_f(m, 1.5f),
                              spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_BEFORE, T_F1))), spv_f(m, 0.5f / 255.f)))))
               spv_kill(m);
            spv_endif(m, &other);
         }
         else
         {
            /* (what is under all of them asks for nobody) */
            draws = spv_or(m, spv_or(m, is_own, spv_and(m, translucent, over)),
                  spv_cond(spv_lt(m, spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_TRANSLUCENT, T_F1), spv_f(m, -0.5f))));
            if (spv_if(m, &other, spv_not(m, draws)))
               spv_kill(m);
            spv_endif(m, &other);
            over_it = spv_step(m, spv_f(m, MOTION_MIXED), blue);
            /* (all of it where the frame before has nothing of it, and what
             * is in front of the scene known by a level of 2) */
            mask = spv_max(m, spv_max(m, spv_mul(m, fresh, spv_f(m, MOTION_NEW / 255.f)), fade),
                  spv_mul(m, front, spv_f(m, 2.f / 255.f)));
            /* 1 where the frame before is asked: it is not new, this is not of
             * those that may be seen through, and is the pixel's writer or, of
             * what is under all of them, nothing is mixed over it */
            whole = spv_mul(m, spv_step(m, spv_f(m, 0.5f), spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_BEFORE, T_F1)),
                  spv_mul(m, spv_sub(m, spv_f(m, 1.f), fresh), spv_mul(m, spv_max(m, spv_step(m, blue, spv_f(m, 0.5f / 255.f)),
                              spv_step(m, spv_f(m, -0.5f), spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_TRANSLUCENT, T_F1))),
                        spv_step(m, spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_TRANSLUCENT, T_F1), spv_f(m, 0.5f)))));
         }
      }
      else
         mask = spv_min(m, spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_TRANSLUCENT, T_F1), spv_f(m, MOTION_NEW / 255.f));
      motion = spv_local(m, T_F2);
      spv_store(m, motion, load_input(m, in_motion));
      /* and how much nearer it was there, as one over how far away: the
       * planes' w says (upscaler_planes_near) */
      was_near = spv_local(m, T_F1);
      spv_store(m, was_near, spv_f(m, 1.f));
      a0 = load_input(m, plane[0]);
      a1 = load_input(m, plane[1]);
      aw = load_input(m, plane[2]);
      d0 = load_input(m, plane[3]);
      d1 = load_input(m, plane[4]);
      dw = load_input(m, plane[5]);
      if (spv_if(m, &has_planes, spv_not(m, spv_cond(spv_all(m, spv_eq(m, aw, spv_zero(m, T_F3)))))))
      {
         /* The pixel was where the primitive before, planes A + D, gave
          * the attributes over w it has here, u and v: on the two lines
          * (A + D - u AW - u DW) . x' = 0. With x' = x + d and
          * (A - u AW) . x = 0 that is a 2x2 system in d, exact in it,
          * and only the differences D carry the motion. */
         spv_v from = spv_sub(m, spv_xy(m, load_input(m, fc)),
               spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_ORIGIN, T_F2));
         x = spv_vec3(m, spv_x(m, from, 0), spv_x(m, from, 1), spv_f(m, 1.f));
         w = spv_dot(m, aw, x);
         if (spv_if(m, &has_w, spv_cond(spv_ne(m, w, spv_f(m, 0.f)))))
         {
            spv_v u   = spv_div(m, spv_dot(m, a0, x), w);
            spv_v v   = spv_div(m, spv_dot(m, a1, x), w);
            spv_v sum = spv_add(m, aw, dw);
            spv_v l0  = spv_sub(m, spv_add(m, a0, d0), spv_mul(m, spv_spread(m, u, 3), sum));
            spv_v l1  = spv_sub(m, spv_add(m, a1, d1), spv_mul(m, spv_spread(m, v, 3), sum));
            spv_v r0  = spv_dot(m, spv_sub(m, d0, spv_mul(m, spv_spread(m, u, 3), dw)), x);
            spv_v r1  = spv_dot(m, spv_sub(m, d1, spv_mul(m, spv_spread(m, v, 3), dw)), x);
            spv_v det = spv_sub(m, spv_mul(m, spv_x(m, l0, 0), spv_x(m, l1, 1)),
                  spv_mul(m, spv_x(m, l0, 1), spv_x(m, l1, 0)));
            if (spv_if(m, &has_det, spv_cond(spv_ne(m, det, spv_f(m, 0.f)))))
            {
               spv_v dx = spv_div(m, spv_sub(m, spv_mul(m, r1, spv_x(m, l0, 1)), spv_mul(m, r0, spv_x(m, l1, 1))), det);
               spv_v dy = spv_div(m, spv_sub(m, spv_mul(m, r0, spv_x(m, l1, 0)), spv_mul(m, r1, spv_x(m, l0, 0))), det);
               farthest = spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_FARTHEST, T_F1);
               if (spv_if(m, &near_enough, spv_and(m, spv_cond(spv_le(m, spv_abs(m, dx), farthest)),
                           spv_cond(spv_le(m, spv_abs(m, dy), farthest)))))
                  spv_store(m, motion, spv_vec2(m, dx, dy));
               spv_endif(m, &near_enough);
            }
            spv_endif(m, &has_det);
            {
               const spv_v by = spv_load(m, motion);
               spv_store(m, was_near, spv_clamp(m, spv_div(m, spv_dot(m, sum, spv_vec3(m, spv_add(m, spv_x(m, x, 0), spv_x(m, by, 0)),
                                 spv_add(m, spv_x(m, x, 1), spv_x(m, by, 1)), spv_f(m, 1.f))), w), 0.5f, 2.f));
            }
         }
         spv_endif(m, &has_w);
      }
      spv_endif(m, &has_planes);
      if (writer)
         was_at = spv_sub(m, spv_f(m, 1.f), spv_mul(m, spv_add(m, spv_sub(m, spv_f(m, 1.f),
                        spv_x(m, load_input(m, fc), 2)), slope), spv_load(m, was_near)));
      if (seen)
      {
         /* a twentieth of a pixel apart is nothing, a quarter is all */
         spv_v from  = spv_fetch(m, spv_load_sampler(m, behind, spv_sampled_image(m, 0, 0)),
               spv_to_int(m, spv_xy(m, load_input(m, fc))));
         spv_v apart = spv_abs(m, spv_sub(m, spv_load(m, motion), spv_xy(m, from)));
         apart = spv_max(m, spv_x(m, apart, 0), spv_x(m, apart, 1));
         apart = spv_clamp(m, spv_sub(m, spv_mul(m, apart, spv_f(m, 5.f)), spv_f(m, 0.25f)), 0.f, 1.f);
         mask  = spv_max(m, spv_mul(m, mask, spv_max(m, apart, fresh)), fade);
         /* (even, and not 2) */
         mask  = spv_min(m, spv_floor(m, spv_add(m, spv_mul(m, mask, spv_f(m, 127.f)), spv_f(m, 0.5f))), spv_f(m, MOTION_NEW / 2.f));
         mask  = spv_mul(m, spv_mul(m, mask, spv_step(m, spv_f(m, 1.5f), mask)), spv_f(m, 2.f / 255.f));
         /* What moves apart over it did so in the frame before, or was not
          * there: that its mask was more is told of in the next too. */
         {
            spv_if_t apart_, inside;
            spv_var  most = spv_local(m, T_F1);
            spv_store(m, most, mask);
            if (spv_if(m, &apart_, spv_and(m, spv_cond(spv_ge(m, mask, spv_f(m, MOTION_MIXED))),
                        spv_cond(spv_gt(m, spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_BEFORE, T_F1), spv_f(m, 0.5f))))))
            {
               spv_v was  = spv_add(m, spv_xy(m, load_input(m, fc)),
                     spv_mix(m, spv_xy(m, from), spv_load(m, motion), spv_spread(m, own_of, 2)));
               spv_v part = spv_mul(m, was, spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_INV_RESOLUTION, T_F2));
               spv_v u    = spv_x(m, part, 0), v = spv_x(m, part, 1);
               if (spv_if(m, &inside, spv_and(m,
                           spv_and(m, spv_cond(spv_ge(m, u, spv_f(m, 0.f))), spv_cond(spv_ge(m, v, spv_f(m, 0.f)))),
                           spv_and(m, spv_cond(spv_lt(m, u, spv_f(m, 1.f))), spv_cond(spv_lt(m, v, spv_f(m, 1.f)))))))
               {
                  spv_v had = spv_x(m, spv_fetch(m, spv_load_sampler(m, masks, spv_sampled_image(m, 0, 0)), spv_to_int(m, was)), 0);
                  had = spv_floor(m, spv_add(m, spv_mul(m, had, spv_f(m, 255.f)), spv_f(m, 0.5f)));
                  had = spv_mul(m, motion_less(m, had), spv_f(m, 1.f / 255.f));
                  /* (but where it is far more than is mixed here, for that
                   * alone is what the next frame has of it) */
                  had = spv_mul(m, had, spv_step(m, had, spv_mul(m, mask, spv_f(m, 2.f))));
                  spv_store(m, most, spv_max(m, mask, had));
               }
               spv_endif(m, &inside);
            }
            spv_endif(m, &apart_);
            mask = spv_load(m, most);
         }
         /* (all of it, for this one frame, where the frame before had what
          * hid it, or did not have it in view) */
         {
            spv_if_t mine, barred;
            spv_var  out = spv_local(m, T_F1);
            spv_store(m, out, mask);
            if (spv_if(m, &mine, spv_cond(spv_gt(m, whole, spv_f(m, 0.5f)))))
            {
               spv_v was = spv_add(m, spv_xy(m, load_input(m, fc)), spv_load(m, motion));
               motion_uncovered(m, push, depths, was, was_at, front, spv_abs(m, spv_load(m, motion)), out);
               if (spv_if(m, &barred, spv_and(m, motion_in_view(m, push, spv_xy(m, load_input(m, fc))),
                           spv_not(m, motion_in_view(m, push, was)))))
                  spv_store(m, out, spv_f(m, MOTION_NO_HISTORY / 255.f));
               spv_endif(m, &barred);
            }
            spv_endif(m, &mine);
            mask = spv_sub(m, spv_load(m, out), spv_mul(m, spv_step(m, spv_f(m, MOTION_MIXED), mask),
                     spv_mul(m, spv_step(m, spv_f(m, (MOTION_NEW + 0.5f) / 255.f), spv_load(m, out)),
                        spv_f(m, (MOTION_NO_HISTORY - MOTION_NEW) / 255.f))));
         }
      }
      else if (writer)
      {
         /* What was mixed over the pixel where it was is in its history:
          * a level more than it was, which is odd, and what is odd was not
          * in the frame before but in the one before that. A level of 2 is
          * what was in front of the scene: what comes out from behind it has
          * no history (but for what stands still by its edge, which is behind
          * it and beside it in turns, as the frames are jittered). */
         spv_if_t had, inside, barred;
         spv_var  out = spv_local(m, T_F1);
         spv_store(m, out, mask);
         if (spv_if(m, &had, spv_cond(spv_gt(m, whole, spv_f(m, 0.5f)))))
         {
            spv_v was  = spv_add(m, spv_xy(m, load_input(m, fc)), spv_load(m, motion));
            spv_v part = spv_mul(m, was, spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_INV_RESOLUTION, T_F2));
            spv_v u    = spv_x(m, part, 0), v = spv_x(m, part, 1);
            if (spv_if(m, &inside, spv_and(m,
                        spv_and(m, spv_cond(spv_ge(m, u, spv_f(m, 0.f))), spv_cond(spv_ge(m, v, spv_f(m, 0.f)))),
                        spv_and(m, spv_cond(spv_lt(m, u, spv_f(m, 1.f))), spv_cond(spv_lt(m, v, spv_f(m, 1.f)))))))
            {
               spv_v had_of = spv_x(m, spv_fetch(m, spv_load_sampler(m, behind, spv_sampled_image(m, 0, 0)),
                        spv_to_int(m, was)), 0);
               spv_v level  = spv_floor(m, spv_add(m, spv_mul(m, had_of, spv_f(m, 255.f)), spv_f(m, 0.5f)));
               spv_v odd    = spv_sub(m, level, spv_mul(m, spv_floor(m, spv_mul(m, level, spv_f(m, 0.5f))), spv_f(m, 2.f)));
               spv_v far_   = spv_abs(m, spv_load(m, motion));
               spv_v behind_it = spv_mul(m, spv_step(m, level, spv_f(m, 2.5f)),
                     spv_mul(m, spv_sub(m, spv_f(m, 1.f), front),
                        spv_mul(m, spv_f(m, MOTION_NO_HISTORY / 255.f),
                           spv_step(m, spv_f(m, 0.5f), spv_max(m, spv_x(m, far_, 0), spv_x(m, far_, 1))))));
               /* (and less than that where something is mixed over it here
                * too) */
               spv_v less    = spv_max(m, spv_sub(m, motion_less(m, level), spv_f(m, 1.f)), spv_f(m, 0.f));
               spv_v carried = spv_mul(m, spv_mul(m, spv_mix(m, spv_add(m, level, spv_f(m, 1.f)),
                           less, over_it), spv_f(m, 1.f / 255.f)),
                     spv_step(m, spv_f(m, 2.5f), level));
               spv_store(m, out, spv_max(m, mask, spv_mul(m, spv_max(m, behind_it, carried),
                           spv_mul(m, spv_sub(m, spv_f(m, 1.f), odd), spv_step(m, spv_f(m, 0.5f), level)))));
               motion_uncovered(m, push, depths, was, was_at, front, far_, out);
            }
            spv_endif(m, &inside);
            /* (what comes out from under a black bar was not there, and in
             * the next frame it was: odd) */
            if (spv_if(m, &barred, spv_and(m, motion_in_view(m, push, spv_xy(m, load_input(m, fc))),
                        spv_not(m, motion_in_view(m, push, was)))))
               spv_store(m, out, spv_f(m, MOTION_NO_HISTORY / 255.f));
            spv_endif(m, &barred);
         }
         spv_endif(m, &had);
         mask = spv_sub(m, spv_load(m, out), spv_mul(m, over_it, spv_mul(m, spv_step(m, spv_f(m, (MOTION_NEW + 0.5f) / 255.f),
                        spv_load(m, out)), spv_f(m, (MOTION_NO_HISTORY - MOTION_NEW) / 255.f))));
         spv_store(m, frag_motion, spv_load(m, motion));
      }
      if (writer)
      {
         spv_if_t again;
         spv_var  out = spv_local(m, T_F1);
         spv_store(m, out, mask);
         if (spv_if(m, &again, spv_cond(spv_gt(m, spv_load_member(m, push, SPV_PUSH_CONSTANT, MP_BEFORE, T_F1), spv_f(m, 1.5f)))))
            spv_store(m, out, spv_x(m, spv_fetch(m, spv_load_sampler(m, behind, spv_sampled_image(m, 0, 0)),
                        spv_to_int(m, spv_xy(m, load_input(m, fc)))), 0));
         spv_endif(m, &again);
         mask = spv_load(m, out);
      }
      else
         spv_store(m, frag_motion, spv_load(m, motion));
      spv_store(m, frag_translucent, mask);
   }
   spv_end_main(m);
   return spv_finish(m, count);
}
