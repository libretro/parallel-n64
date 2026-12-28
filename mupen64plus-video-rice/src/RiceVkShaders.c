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
/* Rice's shaders on Vulkan (RiceVkShaders.h). C89. */
#include <stddef.h>

#include "vk_shaders.h"
#include "RiceVkShaders.h"
#include "CombinerDefs.h"

/* the uniform block's members, in rice_vk_values' order */
enum { U_PRIM = 0, U_ENV, U_ENV_FRAC, U_PRIM_FRAC, U_FOG_COLOR, U_FOG, U_FILL, U_KEY_CENTER, U_KEY_SCALE, U_COUNT };
/* the push block's, as vk_shaders.h has it */
enum { PC_OPS = 0, PC_FLAGS, PC_COUNT };

static uint32_t declare_values(spv_module *m)
{
    uint32_t members[U_COUNT];
    uint32_t block, ubo;
    unsigned i;
    for (i = 0; i < U_COUNT; i++)
        members[i] = spv_type(m, T_F4);
    block = spv_struct(m, members, U_COUNT);
    spv_decorate(m, block, SPV_DEC_BLOCK);
    for (i = 0; i < U_COUNT; i++)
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

static spv_v value(spv_module *m, uint32_t ubo, int member)
{
    return spv_load_member(m, ubo, SPV_UNIFORM, (uint32_t)member, T_F4);
}

const uint32_t *rice_vk_vertex(spv_module *m, unsigned *count)
{
    uint32_t ubo;
    spv_v a_pos, a_col, a_tc0, a_tc1, a_fog;
    spv_var pos, v_shade, v_tc0, v_tc1, v_fog;

    spv_begin(m, SPV_STAGE_VERTEX);
    ubo     = declare_values(m);
    pos     = spv_builtin_out(m, T_F4, SPV_BUILTIN_POSITION);
    a_pos   = spv_input(m, T_F4, 0);
    a_col   = spv_input(m, T_F4, 1);
    a_tc0   = spv_input(m, T_F2, 2);
    a_tc1   = spv_input(m, T_F2, 3);
    a_fog   = spv_input(m, T_F1, 4);
    v_shade = spv_output(m, T_F4, 0);
    v_tc0   = spv_output(m, T_F2, 1);
    v_tc1   = spv_output(m, T_F2, 2);
    v_fog   = spv_output(m, T_F2, 3);

    spv_begin_main(m);
    {
        spv_v p   = load_in(m, a_pos);
        spv_v w   = spv_x(m, p, 3);
        spv_v fog = value(m, ubo, U_FOG);
        spv_v lo  = spv_x(m, fog, 0), hi = spv_x(m, fog, 1);
        /* GL's clip space: its depth's -w..w as Vulkan's 0..w */
        spv_store(m, pos, spv_vec4(m, spv_x(m, p, 0), spv_x(m, p, 1),
                 spv_mul(m, spv_add(m, spv_x(m, p, 2), w), spv_f(m, 0.5f)), w));
        /* the shade and the fog times W, as the GL shader has them */
        w = spv_max(m, w, spv_f(m, 1.0f / 65536.0f));
        spv_store(m, v_shade, spv_mul(m, load_in(m, a_col), spv_spread(m, w, 4)));
        spv_store(m, v_tc0, load_in(m, a_tc0));
        spv_store(m, v_tc1, load_in(m, a_tc1));
        spv_store(m, v_fog, spv_vec2(m, spv_mul(m, spv_clamp(m, spv_div(m, spv_sub(m, hi, load_in(m, a_fog)),
                          spv_sub(m, hi, lo)), 0.f, 1.f), w), w));
    }
    spv_end_main(m);
    return spv_finish(m, count);
}

/* @key a combiner's own: its flags known while writing */
static spv_c flag(spv_module *m, spv_v flags, const int *key, int bit)
{
    if (key)
        return spv_known(key[RICE_VK_KEY - 1] & bit);
    return spv_cond(spv_ne(m, spv_band(m, flags, spv_i(m, bit)), spv_i(m, 0)));
}

/* whether a used stage of @key reads input @a or @b */
static int reads(const int *key, int a, int b)
{
    int i;
    if (!key)
        return 1;
    if (key[RICE_VK_KEY - 1] & RICE_VK_COPY)
        return a == MUX_TEXEL0;
    for (i = 0; i < 16; i++)
        if (key[RICE_VK_KEY - 1] & (RICE_VK_USED0 << (i >> 2)))
        {
            const int x = key[i] % RICE_VK_INPUTS;
            if (x == a || x == b)
                return 1;
        }
    return 0;
}

/* @key NULL: the shared program, the combiner read from what is pushed. Or
 * a combiner's own: only the arms that run, each input taken where it is,
 * computing what the shared one does step for step. */
static const uint32_t *write_fragment(spv_module *m, const int *key, unsigned *count)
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
        spv_v fog   = value(m, ubo, U_FOG);
        spv_v ref   = spv_x(m, fog, 2);
        spv_var out = spv_local(m, T_F4);
        spv_if_t fill, copy, k;
        spv_v t0 = spv_zero(m, T_F4);
        if (reads(key, MUX_TEXEL0, MUX_T0_ALPHA))
            t0 = spv_sample(m, spv_load_sampler(m, tex0, spv_sampled_image(m, 0, 0)), load_in(m, v_tc0));

        if (spv_if(m, &fill, flag(m, flags, key, RICE_VK_FILL)))
            spv_store(m, out, value(m, ubo, U_FILL));
        if (spv_else(m, &fill))
        {
            if (spv_if(m, &copy, flag(m, flags, key, RICE_VK_COPY)))
            {
                spv_store(m, out, t0);
                /* the copy program always tests */
                if (spv_if(m, &k, spv_cond(spv_lt(m, spv_x(m, t0, 3), ref))))
                    spv_kill(m);
                spv_endif(m, &k);
            }
            if (spv_else(m, &copy))
            {
                spv_v t1 = spv_zero(m, T_F4);
                spv_v prim = value(m, ubo, U_PRIM), env = value(m, ubo, U_ENV);
                spv_v fog_w = load_in(m, v_fog);
                spv_v shade = spv_div(m, load_in(m, v_shade), spv_spread(m, spv_x(m, fog_w, 1), 4));
                spv_v one = spv_vec(m, T_F4, 1.f, 1.f, 1.f, 1.f), zero = spv_zero(m, T_F4);
                /* the inputs by MUX_, then each with its alpha in all four:
                 * what a colour's replicated alpha reads */
                spv_var in = { 0, 0 };
                spv_var comb = spv_local(m, T_F4);
                spv_v v[RICE_VK_INPUTS], c = zero;
                int i, st;

                if (reads(key, MUX_TEXEL1, MUX_T1_ALPHA))
                    t1 = spv_sample(m, spv_load_sampler(m, tex1, spv_sampled_image(m, 0, 0)), load_in(m, v_tc1));

                v[0] = zero; v[1] = one; v[2] = zero; v[3] = t0; v[4] = t1; v[5] = prim;
                v[6] = shade; v[7] = env; v[8] = zero; v[9] = t0; v[10] = t1; v[11] = prim;
                v[12] = shade; v[13] = env;
                v[14] = spv_spread(m, spv_x(m, value(m, ubo, U_ENV_FRAC), 3), 4);
                v[15] = spv_spread(m, spv_x(m, value(m, ubo, U_PRIM_FRAC), 3), 4);
                {
                    spv_v center = value(m, ubo, U_KEY_CENTER), scale = value(m, ubo, U_KEY_SCALE);
                    v[MUX_K5] = spv_spread(m, spv_x(m, scale, 3), 4);
                    v[MUX_UNK] = zero;
                    v[MUX_K4] = spv_spread(m, spv_x(m, center, 3), 4);
                    v[MUX_CENTER] = spv_vec3_1(m, spv_xyz(m, center), spv_f(m, 0.0f));
                    v[MUX_SCALE] = spv_vec3_1(m, spv_xyz(m, scale), spv_f(m, 0.0f));
                }
                if (!key)
                    in = spv_local_array(m, T_F4, 2 * RICE_VK_INPUTS);
                for (i = 0; !key && i < RICE_VK_INPUTS; i++)
                {
                    spv_store_at(m, in, (uint32_t)i, v[i]);
                    spv_store_at(m, in, (uint32_t)(RICE_VK_INPUTS + i), spv_spread(m, spv_x(m, v[i], 3), 4));
                }
                spv_store(m, comb, zero);

                for (st = 0; st < 4; st++)
                {
                    spv_if_t used;
                    if (spv_if(m, &used, flag(m, flags, key, RICE_VK_USED0 << st)))
                    {
                        spv_v op[4], r;
                        spv_if_t sat;
                        spv_var res = spv_local(m, (st & 1) ? T_F1 : T_F3);
                        for (i = 0; i < 4; i++)
                        {
                            spv_v x;
                            if (key)
                            {
                                /* COMBINED and COMBALPHA: the stages' so far */
                                const int n = key[4 * st + i] % RICE_VK_INPUTS;
                                x = n == MUX_COMBINED || n == MUX_COMBALPHA ? c : v[n];
                                if (key[4 * st + i] >= RICE_VK_INPUTS)
                                    x = spv_spread(m, spv_x(m, x, 3), 4);
                            }
                            else
                                x = spv_load_at(m, in, spv_load_member_at(m, pc, SPV_PUSH_CONSTANT, PC_OPS,
                                         spv_i(m, 4 * st + i), T_I1));
                            op[i] = (st & 1) ? spv_x(m, x, 3) : spv_xyz(m, x);
                        }
                        spv_store(m, res, spv_add(m, spv_mul(m, spv_sub(m, op[0], op[1]), op[2]), op[3]));
                        if (spv_if(m, &sat, flag(m, flags, key, RICE_VK_SAT0 << st)))
                            spv_store(m, res, spv_clamp(m, spv_load(m, res), 0.f, 1.f));
                        spv_endif(m, &sat);
                        r = spv_load(m, res);
                        c = spv_load(m, comb);
                        c = (st & 1) ? spv_vec3_1(m, spv_xyz(m, c), r) : spv_vec3_1(m, r, spv_x(m, c, 3));
                        spv_store(m, comb, c);
                        /* COMBINED and COMBALPHA read it from here on */
                        if (key)
                            continue;
                        spv_store_at(m, in, MUX_COMBINED, c);
                        spv_store_at(m, in, MUX_COMBALPHA, c);
                        spv_store_at(m, in, RICE_VK_INPUTS + MUX_COMBINED, spv_spread(m, spv_x(m, c, 3), 4));
                        spv_store_at(m, in, RICE_VK_INPUTS + MUX_COMBALPHA, spv_spread(m, spv_x(m, c, 3), 4));
                    }
                    spv_endif(m, &used);
                }
                spv_store(m, out, spv_load(m, comb));
                if (spv_if(m, &k, flag(m, flags, key, RICE_VK_FOG)))
                {
                    spv_v cc = spv_load(m, comb);
                    spv_v fc = value(m, ubo, U_FOG_COLOR);
                    spv_store(m, out, spv_vec3_1(m, spv_mix(m, spv_xyz(m, fc), spv_xyz(m, cc),
                                    spv_spread(m, spv_div(m, spv_x(m, fog_w, 0), spv_x(m, fog_w, 1)), 3)), spv_x(m, cc, 3)));
                }
                spv_endif(m, &k);
                if (spv_if(m, &k, flag(m, flags, key, RICE_VK_ALPHA)))
                {
                    spv_if_t d;
                    if (spv_if(m, &d, spv_cond(spv_lt(m, spv_x(m, spv_load(m, out), 3), ref))))
                        spv_kill(m);
                    spv_endif(m, &d);
                }
                spv_endif(m, &k);
            }
            spv_endif(m, &copy);
        }
        spv_endif(m, &fill);
        spv_store(m, color, spv_load(m, out));
    }
    spv_end_main(m);
    return spv_finish(m, count);
}

const uint32_t *rice_vk_fragment(spv_module *m, unsigned *count)
{
    return write_fragment(m, NULL, count);
}

const uint32_t *rice_vk_fragment_own(spv_module *m, const int *key, unsigned *count)
{
    return write_fragment(m, key, count);
}
