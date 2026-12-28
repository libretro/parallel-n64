/* glN64's shaders on Vulkan (gln64VkShaders.h). C89. */
#include <stddef.h>

#include "vk_shaders.h"
#include "gln64VkShaders.h"
#include "Combiner.h"

/* the push block's, as vk_shaders.h has it */
enum { PC_OPS = 0, PC_FLAGS, PC_COUNT };

#define U_VEC4S (GLN64_VK_FLOATS / 4)

/* (GLN64_VK_THREE_POINT's two, in the sixth) */
const uint8_t gln64_vk_known[U_VEC4S] = {
   0, 0, 0, 0, 0, 3 << (GLN64_VK_THREE_POINT & 3), 0, 0, 0, 0
};

static uint32_t declare_values(spv_module *m)
{
   uint32_t members[U_VEC4S];
   uint32_t block, ubo;
   unsigned i;
   for (i = 0; i < U_VEC4S; i++)
      members[i] = spv_type(m, T_F4);
   block = spv_struct(m, members, U_VEC4S);
   spv_decorate(m, block, SPV_DEC_BLOCK);
   for (i = 0; i < U_VEC4S; i++)
      spv_member_decorate(m, block, i, SPV_DEC_OFFSET, i * 16u);
   ubo = spv_global(m, block, SPV_UNIFORM);
   spv_decorate1(m, ubo, SPV_DEC_SET, 0);
   spv_decorate1(m, ubo, SPV_DEC_BINDING, VKR_BIND_VALUES);
   return ubo;
}

static uint32_t declare_push(spv_module *m)
{
   uint32_t members[PC_COUNT];
   uint32_t block;
   members[PC_OPS]   = spv_array_type(m, spv_type(m, T_I1), 16, 4);
   members[PC_FLAGS] = spv_type(m, T_I1);
   block = spv_struct(m, members, PC_COUNT);
   spv_decorate(m, block, SPV_DEC_BLOCK);
   spv_member_decorate(m, block, PC_OPS, SPV_DEC_OFFSET, (uint32_t)offsetof(vkr_push, ops));
   spv_member_decorate(m, block, PC_FLAGS, SPV_DEC_OFFSET, (uint32_t)offsetof(vkr_push, flags));
   return spv_global(m, block, SPV_PUSH_CONSTANT);
}

static uint32_t declare_sampler(spv_module *m, uint32_t binding)
{
   uint32_t id = spv_global(m, spv_sampled_image(m, 0, 0), SPV_UNIFORM_CONSTANT);
   spv_decorate1(m, id, SPV_DEC_SET, 0);
   spv_decorate1(m, id, SPV_DEC_BINDING, binding);
   return id;
}

static spv_v load_in(spv_module *m, spv_v in)
{
   spv_var v;
   v.id = in.id;
   v.t  = in.t;
   return spv_load(m, v);
}

/* the vec4 holding float @at of the block */
static spv_v vec4_of(spv_module *m, uint32_t ubo, int at)
{
   return spv_load_member(m, ubo, SPV_UNIFORM, (uint32_t)(at / 4), T_F4);
}

static spv_v value(spv_module *m, uint32_t ubo, int at)
{
   return spv_x(m, vec4_of(m, ubo, at), (uint32_t)(at & 3));
}

/* the vec2 at float @at, @at even */
static spv_v value2(spv_module *m, uint32_t ubo, int at)
{
   spv_v v = vec4_of(m, ubo, at);
   return (at & 2) ? spv_vec2(m, spv_x(m, v, 2), spv_x(m, v, 3)) : spv_xy(m, v);
}

const uint32_t *gln64_vk_vertex(spv_module *m, int zhack, unsigned *count)
{
   uint32_t ubo;
   spv_v a_pos, a_col, a_tc0, a_tc1;
   spv_var pos, v_shade, v_tc0, v_tc1, v_fog;

   spv_begin(m, SPV_STAGE_VERTEX);
   ubo     = declare_values(m);
   pos     = spv_builtin_out(m, T_F4, SPV_BUILTIN_POSITION);
   a_pos   = spv_input(m, T_F4, 0);
   a_col   = spv_input(m, T_F4, 1);
   a_tc0   = spv_input(m, T_F2, 2);
   a_tc1   = spv_input(m, T_F2, 3);
   v_shade = spv_output(m, T_F4, 0);
   v_tc0   = spv_output(m, T_F2, 1);
   v_tc1   = spv_output(m, T_F2, 2);
   v_fog   = spv_output(m, T_F2, 3);

   spv_begin_main(m);
   {
      spv_v p  = load_in(m, a_pos);
      spv_v z  = spv_x(m, p, 2), w = spv_x(m, p, 3);
      spv_v t0 = load_in(m, a_tc0);
      spv_var z_out = spv_local(m, T_F1);
      spv_if_t tri, fog;
      spv_c is_tri = spv_cond(spv_eq(m, value(m, ubo, GLN64_VK_RENDER), spv_f(m, 1.0f)));

      /* the shade and the fog times W, as ShaderCombiner.c has them */
      spv_v on_screen = spv_max(m, w, spv_f(m, 1.0f / 65536.0f));

      spv_store(m, v_shade, spv_mul(m, load_in(m, a_col), spv_spread(m, on_screen, 4)));
      spv_store(m, z_out, z);
      /* the triangles' texture coordinates as the GL vertex shader has
       * them: uTexScale's s for tile 0, its t for tile 1, each of the
       * tile's two coordinates scaled by it */
      if (spv_if(m, &tri, is_tri))
      {
         int t;
         for (t = 0; t < 2; t++)
         {
            spv_v scale = spv_x(m, value2(m, ubo, GLN64_VK_TEX_SCALE), (uint32_t)t);
            spv_v sh    = value2(m, ubo, GLN64_VK_SHIFT_SCALE + 2 * t);
            spv_v off   = spv_sub(m, value2(m, ubo, GLN64_VK_CACHE_OFF + 2 * t),
                                  value2(m, ubo, GLN64_VK_TEX_OFFSET + 2 * t));
            spv_v tc = spv_mul(m, spv_add(m, spv_mul(m, t0, spv_mul(m, spv_spread(m, scale, 2), sh)), off),
                               value2(m, ubo, GLN64_VK_CACHE_SCALE + 2 * t));
            spv_store(m, t ? v_tc1 : v_tc0, tc);
         }
         if (zhack)
            spv_store(m, z_out, spv_mul(m, spv_add(m, z, spv_mul(m, w, spv_f(m, 9.0f))), spv_f(m, 0.1f)));
      }
      if (spv_else(m, &tri))
      {
         spv_store(m, v_tc0, t0);
         spv_store(m, v_tc1, load_in(m, a_tc1));
      }
      spv_endif(m, &tri);

      /* the fog's factor, where it is on (left 0 where not: nothing
       * reads it then) */
      spv_store(m, v_fog, spv_vec2(m, spv_f(m, 0.0f), on_screen));
      if (spv_if(m, &fog, spv_cond(spv_ne(m, value(m, ubo, GLN64_VK_FOG_ON), spv_f(m, 0.0f)))))
      {
         spv_v f = spv_add(m, spv_mul(m, spv_max(m, spv_f(m, -1.0f), spv_div(m, z, w)),
                                      value(m, ubo, GLN64_VK_FOG_SCALE)),
                           value(m, ubo, GLN64_VK_FOG_OFFSET));
         spv_store(m, v_fog, spv_vec2(m, spv_mul(m, spv_clamp(m, f, 0.f, 1.f), on_screen), on_screen));
      }
      spv_endif(m, &fog);

      /* GL's clip space: its depth's -w..w as Vulkan's 0..w */
      spv_store(m, pos, spv_vec4(m, spv_x(m, p, 0), spv_x(m, p, 1),
               spv_mul(m, spv_add(m, spv_load(m, z_out), w), spv_f(m, 0.5f)), w));
   }
   spv_end_main(m);
   return spv_finish(m, count);
}

/* @key a combiner's own: its flags known while writing */
static spv_c flag(spv_module *m, spv_v flags, const int *key, int bit)
{
   if (key)
      return spv_known(key[GLN64_VK_KEY - 1] & bit);
   return spv_cond(spv_ne(m, spv_band(m, flags, spv_i(m, bit)), spv_i(m, 0)));
}

/* whether a used stage of @key reads input @a or @b */
static int reads(const int *key, int a, int b)
{
   int i;
   if (!key)
      return 1;
   for (i = 0; i < 16; i++)
      if ((key[GLN64_VK_KEY - 1] & (GLN64_VK_USED0 << (i >> 2))) && (key[i] == a || key[i] == b))
         return 1;
   return 0;
}

/* Tile @t's texel, as readTexel in ShaderCombiner.c has it */
static spv_v read_texel(spv_module *m, uint32_t ubo, uint32_t tex, spv_v tc, int t, int three_point)
{
   uint32_t s = spv_load_sampler(m, tex, spv_sampled_image(m, 0, 0));
   spv_var out;
   spv_if_t b;
   if (m->less & SPV_LESS_TAPS)
      m->linear |= three_point ? 1u << t : 0u;
   if (!three_point || (m->less & SPV_LESS_TAPS))
      return spv_sample(m, s, tc);
   out = spv_local(m, T_F4);
   if (spv_if(m, &b, spv_cond(spv_ne(m, value(m, ubo, GLN64_VK_THREE_POINT + t), spv_f(m, 0.0f)))))
   {
      spv_v scale = value2(m, ubo, GLN64_VK_CACHE_SCALE + 2 * t);
      spv_v off = spv_fract(m, spv_sub(m, spv_div(m, tc, scale), spv_vec(m, T_F2, 0.5f, 0.5f, 0, 0)));
      spv_v x, y, c0, c1, c2;
      if (m->terse)
         spv_store(m, out, vkr_terse_filter(m, s, tc, spv_div(m, spv_vec(m, T_F2, 1.f, 1.f, 0, 0), scale), 0));
      else
      {
         off = spv_sub(m, off, spv_spread(m, spv_step(m, spv_f(m, 1.0f),
                     spv_add(m, spv_x(m, off, 0), spv_x(m, off, 1))), 2));
         x  = spv_x(m, off, 0);
         y  = spv_x(m, off, 1);
         c0 = spv_sample(m, s, spv_sub(m, tc, spv_mul(m, off, scale)));
         c1 = spv_sample(m, s, spv_sub(m, tc, spv_mul(m, spv_vec2(m, spv_sub(m, x, spv_sign(m, x)), y), scale)));
         c2 = spv_sample(m, s, spv_sub(m, tc, spv_mul(m, spv_vec2(m, x, spv_sub(m, y, spv_sign(m, y))), scale)));
         spv_store(m, out, spv_add(m, spv_add(m, c0, spv_mul(m, spv_abs(m, x), spv_sub(m, c1, c0))),
                  spv_mul(m, spv_abs(m, y), spv_sub(m, c2, c0))));
      }
   }
   if (spv_else(m, &b))
      spv_store(m, out, spv_sample(m, s, tc));
   spv_endif(m, &b);
   return spv_load(m, out);
}

/* @key NULL: the shared program, the combiner read from what is pushed. Or
 * a combiner's own: only the arms that run, each input taken where it is,
 * computing what the shared one does step for step. */
static const uint32_t *write_fragment(spv_module *m, const int *key, int three_point, unsigned *count)
{
   uint32_t ubo, pc, tex0, tex1;
   spv_v v_shade, v_tc0, v_tc1, v_fog;
   spv_var color;

   spv_begin(m, SPV_STAGE_FRAGMENT);
   ubo   = declare_values(m);
   pc    = declare_push(m);
   tex0  = declare_sampler(m, VKR_BIND_TEX0);
   tex1  = declare_sampler(m, VKR_BIND_TEX1);
   color = spv_output(m, T_F4, 0);
   v_shade = spv_input(m, T_F4, 0);
   v_tc0   = spv_input(m, T_F2, 1);
   v_tc1   = spv_input(m, T_F2, 2);
   v_fog   = spv_input(m, T_F2, 3);

   spv_begin_main(m);
   {
      spv_v flags = spv_load_member(m, pc, SPV_PUSH_CONSTANT, PC_FLAGS, T_I1);
      spv_v t0 = spv_zero(m, T_F4), t1 = spv_zero(m, T_F4);
      spv_v prim  = vec4_of(m, ubo, GLN64_VK_PRIM), env = vec4_of(m, ubo, GLN64_VK_ENV);
      spv_v fog   = load_in(m, v_fog);
      spv_v shade = spv_div(m, load_in(m, v_shade), spv_spread(m, spv_x(m, fog, 1), 4));
      spv_v one = spv_vec(m, T_F4, 1.f, 1.f, 1.f, 1.f), zero = spv_zero(m, T_F4);
      spv_v k = vec4_of(m, ubo, GLN64_VK_ALPHA_REF);
      spv_v v[GLN64_VK_INPUTS];
      spv_var in = { 0, 0 };
      spv_var comb = spv_local(m, T_F4);
      spv_var out  = spv_local(m, T_F4);
      spv_if_t f;
      int i, st;

      /* sampled where every fragment samples: their LOD from neighbours */
      if (reads(key, TEXEL0, TEXEL0_ALPHA))
         t0 = read_texel(m, ubo, tex0, load_in(m, v_tc0), 0, three_point);
      if (reads(key, TEXEL1, TEXEL1_ALPHA))
         t1 = read_texel(m, ubo, tex1, load_in(m, v_tc1), 1, three_point);

      /* Combiner.h's inputs, each with its alpha in all four where it is
       * one: what a colour reads of it is .rgb, an alpha .a. The noise
       * is GL's unit 2, where nothing is bound: (0, 0, 0, 1). */
      v[COMBINED] = zero; v[TEXEL0] = t0; v[TEXEL1] = t1; v[PRIMITIVE] = prim;
      v[SHADE] = shade; v[ENVIRONMENT] = env;
      v[CENTER] = vec4_of(m, ubo, GLN64_VK_KEY_CENTER); v[SCALE] = vec4_of(m, ubo, GLN64_VK_KEY_SCALE);
      v[COMBINED_ALPHA] = zero;
      v[TEXEL0_ALPHA] = spv_spread(m, spv_x(m, t0, 3), 4);
      v[TEXEL1_ALPHA] = spv_spread(m, spv_x(m, t1, 3), 4);
      v[PRIMITIVE_ALPHA] = spv_spread(m, spv_x(m, prim, 3), 4);
      v[SHADE_ALPHA] = spv_spread(m, spv_x(m, shade, 3), 4);
      v[ENV_ALPHA] = spv_spread(m, spv_x(m, env, 3), 4);
      v[LOD_FRACTION] = zero;
      v[PRIM_LOD_FRAC] = spv_spread(m, spv_x(m, k, 1), 4);
      v[NOISE] = spv_vec(m, T_F4, 0.f, 0.f, 0.f, 1.f);
      v[K4] = spv_spread(m, spv_x(m, k, 2), 4);
      v[K5] = spv_spread(m, spv_x(m, k, 3), 4);
      v[ONE] = one; v[ZERO] = zero;
      if (!key)
         in = spv_local_array(m, T_F4, GLN64_VK_INPUTS);
      for (i = 0; !key && i < GLN64_VK_INPUTS; i++)
         spv_store_at(m, in, (uint32_t)i, v[i]);
      spv_store(m, comb, zero);

      for (st = 0; st < 4; st++)
      {
         spv_if_t used;
         if (spv_if(m, &used, flag(m, flags, key, GLN64_VK_USED0 << st)))
         {
            spv_v op[4], r, c;
            for (i = 0; i < 4; i++)
            {
               spv_v x;
               if (key)
               {
                  /* COMBINED and COMBINED_ALPHA: the stages' so far */
                  const int n = key[4 * st + i];
                  c = spv_load(m, comb);
                  x = n == COMBINED ? c : n == COMBINED_ALPHA ? spv_spread(m, spv_x(m, c, 3), 4) : v[n];
               }
               else
                  x = spv_load_at(m, in, spv_load_member_at(m, pc, SPV_PUSH_CONSTANT, PC_OPS,
                           spv_i(m, 4 * st + i), T_I1));
               op[i] = (st & 1) ? spv_x(m, x, 3) : spv_xyz(m, x);
            }
            r = spv_add(m, spv_mul(m, spv_sub(m, op[0], op[1]), op[2]), op[3]);
            c = spv_load(m, comb);
            c = (st & 1) ? spv_vec3_1(m, spv_xyz(m, c), r) : spv_vec3_1(m, r, spv_x(m, c, 3));
            spv_store(m, comb, c);
            /* COMBINED and COMBINED_ALPHA read it from here on */
            if (key)
               continue;
            spv_store_at(m, in, COMBINED, c);
            spv_store_at(m, in, COMBINED_ALPHA, spv_spread(m, spv_x(m, c, 3), 4));
         }
         spv_endif(m, &used);
      }
      spv_store(m, out, spv_load(m, comb));
      /* mix(gl_FragColor, uFogColor, vFactor), alpha too */
      if (spv_if(m, &f, flag(m, flags, key, GLN64_VK_FOG)))
         spv_store(m, out, spv_mix(m, spv_load(m, comb), vec4_of(m, ubo, GLN64_VK_FOG_COLOR),
                  spv_spread(m, spv_div(m, spv_x(m, fog, 0), spv_x(m, fog, 1)), 4)));
      spv_endif(m, &f);
      if (spv_if(m, &f, flag(m, flags, key, GLN64_VK_BLENDCOLOR)))
         spv_store(m, out, spv_vec3_1(m, spv_xyz(m, vec4_of(m, ubo, GLN64_VK_FOG_COLOR)),
                  spv_x(m, spv_load(m, out), 3)));
      spv_endif(m, &f);
      for (i = 0; i < 2; i++)
      {
         if (spv_if(m, &f, flag(m, flags, key, i ? GLN64_VK_BLENDTO : GLN64_VK_BLENDFROM)))
         {
            spv_v c = spv_load(m, out), a = spv_x(m, c, 3);
            spv_v in = spv_xyz(m, c), blend = spv_xyz(m, vec4_of(m, ubo, GLN64_VK_FOG_COLOR));
            spv_store(m, out, spv_vec3_1(m, spv_mix(m, i ? blend : in, i ? in : blend, spv_spread(m, a, 3)), a));
         }
         spv_endif(m, &f);
      }
      if (spv_if(m, &f, flag(m, flags, key, GLN64_VK_ALPHA)))
      {
         spv_v a = spv_x(m, spv_load(m, out), 3), ref = spv_x(m, k, 0);
         spv_if_t gt, fail, hack;
         spv_var failed = spv_local(m, T_BOOL);
         if (spv_if(m, &gt, flag(m, flags, key, GLN64_VK_GREATER)))
            spv_store(m, failed, spv_lt(m, a, ref));
         if (spv_else(m, &gt))
            spv_store(m, failed, spv_le(m, a, ref));
         spv_endif(m, &gt);
         if (spv_if(m, &fail, spv_cond(spv_load(m, failed))))
         {
            if (spv_if(m, &hack, flag(m, flags, key, GLN64_VK_HACK)))
               spv_store(m, out, spv_vec3_1(m, spv_xyz(m, spv_load(m, out)), spv_f(m, 0.0f)));
            if (spv_else(m, &hack))
               spv_kill(m);
            spv_endif(m, &hack);
         }
         spv_endif(m, &fail);
      }
      spv_endif(m, &f);
      spv_store(m, color, spv_load(m, out));
   }
   spv_end_main(m);
   return spv_finish(m, count);
}

const uint32_t *gln64_vk_fragment(spv_module *m, int three_point, unsigned *count)
{
   return write_fragment(m, NULL, three_point, count);
}

const uint32_t *gln64_vk_fragment_own(spv_module *m, const int *key, unsigned *count)
{
   return write_fragment(m, key, key[GLN64_VK_KEY - 1] & GLN64_VK_3POINT, count);
}
