/* The D3D renderers' own shaders, as SPIR-V for spv_dxbc.c: what Vulkan
 * does with blit, resolve and clear commands, D3D does by drawing a rect.
 * C89.
 *
 * The rect's vertices are vkr_rect_vertex: the position as drawn (no GL
 * depth range: z is the depth written), and four floats the fragment
 * shader is given as they are: texture coordinates, texel coordinates or
 * a colour. */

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
