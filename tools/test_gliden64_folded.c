/* test_gliden64_folded -- a pipeline's states, told to its shaders.
 *
 * Where a device sets neither culling nor clipping in depth beside its
 * pipelines, GLideN64's generic program is told of them in the push block
 * (vkr_shader_config's folded), so that one pipeline does for each. Here
 * those shaders are run (spv_run.h) beside the plain ones on the same random
 * vertices and pixels: a vertex goes to the same place with the same values,
 * its clip distances are what the fixed clipping goes by, a rect's vertex
 * given to the triangles' shader comes out as the rects' has it, and a pixel
 * has the same colour but where its side is culled, where it has none.
 *
 * C89. */
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_shaders.h"
#include "spv_parse.h"

#define SPV_RUN_UNIT(binding) (binding)
#include "spv_run.h"

#define T_RUNS 400

static spv_module module_;
static unsigned failures, compared, culled_, clipped_;
static uint32_t *kept[3];
static unsigned kept_count[3];

static void keep(unsigned at, const uint32_t *words, unsigned count)
{
   if (!words || !(kept[at] = (uint32_t*)realloc(kept[at], count * 4)))
   {
      printf("FAIL a shader did not fit\n");
      exit(1);
   }
   memcpy(kept[at], words, count * 4);
   kept_count[at] = count;
}

static void parse(unsigned at)
{
   if (spvp_parse(&parsed_, kept[at], kept_count[at]))
   {
      printf("FAIL a shader is not parsed\n");
      exit(1);
   }
}

/* small numbers in the uniforms, of the kind each is */
static void random_values(void)
{
   unsigned i, m, k;
   for (i = 0; i < 1024; i++)
      block_[0][i] = block_[1][i] = 0.0f;
   for (i = 0; i < parsed_.n_vars; i++)
   {
      const uint32_t v = parsed_.vars[i], sc = parsed_.ids[v].a;
      const spvp_struct_info *s = sc == SPVP_SC_UNIFORM ? spvp_struct(&parsed_, spvp_pointee(&parsed_, v)) : NULL;
      for (m = 0; s && m < s->count; m++)
      {
         const uint32_t mt = s->member_type[m], e = parsed_.ids[mt].kind == SPVP_TYPE_ARRAY ? parsed_.ids[mt].a : mt;
         for (k = 0; k < spvp_type_size(&parsed_, mt) / 4 && s->offset[m] / 4 + k < 1024; k++)
         {
            const int32_t whole = rnd(4);
            float *to = &block_[0][s->offset[m] / 4 + k];
            if (parsed_.ids[e].scalar == SPVP_FLOAT)
               *to = rnd01();
            else
               memcpy(to, &whole, 4);
         }
      }
   }
}

static void push(unsigned at, int v) { memcpy(&block_[1][at], &v, 4); }

/* what the shader just run gave: by location, then the position, the depth
 * and the clip distances */
typedef struct outputs { float at[16][4]; float position[4]; float clip[2]; int dead; } outputs;

static void run(outputs *o)
{
   unsigned i, k;
   memset(o, 0, sizeof(*o));
   o->dead = run_spirv();
   for (i = 0; !o->dead && i < parsed_.n_vars; i++)
   {
      const uint32_t v = parsed_.vars[i];
      const spvp_id *s = &parsed_.ids[v];
      const value *e = &elements_[first_element_[v]];
      if (s->a != SPVP_SC_OUTPUT)
         continue;
      if (!(s->flags & SPVP_F_HAS_BUILTIN))
         for (k = 0; k < s->comps; k++)
            o->at[parsed_.deco[v].location][k] = e->w[k].f;
      else if (parsed_.deco[v].builtin == SPVP_BI_CLIP_DISTANCE)
         for (k = 0; k < parsed_.ids[spvp_pointee(&parsed_, v)].b && k < 2; k++)
            o->clip[k] = e[k].w[0].f;
      else
         for (k = 0; k < 4; k++)
            o->position[k] = e->w[k].f;
   }
}

static void fail(const char *what)
{
   if (failures++ < 20)
      printf("FAIL %s\n", what);
}

static void vertex(const vkr_shader_config *plain, const vkr_shader_config *folded, int kind, int through, const char *what)
{
   static const int words[3] = { VKR_PUSH_CLIP_FAR, VKR_PUSH_CLIP_BOTH, 0 };
   unsigned count = 0, i, k;
   const uint32_t *w = vkr_write_vertex(&module_, plain, kind, &count);
   keep(0, w, count);
   w = vkr_write_vertex(&module_, folded, through, &count);
   keep(1, w, count);
   for (i = 0; i < T_RUNS; i++)
   {
      const int word = words[i % 3];
      outputs a, b;
      float far_, near_;
      parse(0);
      random_values();
      for (k = 0; k < 16 * 4; k++)
         in_[k / 4][k % 4] = rnd(3) ? rnd01() * 4.0f - 2.0f : (float)rnd(2);
      in_[0][3] = 0.25f + rnd01();
      push(offsetof(vkr_push, clip_enable) / 4, word & VKR_PUSH_CLIP_FAR);
      run(&a);
      if (kind != through)
      {
         /* a rect's two coordinates, where a triangle's colour is */
         in_[1][2] = in_[2][0];
         in_[1][3] = in_[2][1];
      }
      parse(1);
      push(offsetof(vkr_push, clip_enable) / 4, word | (kind != through ? VKR_PUSH_RECT : 0));
      run(&b);
      if (memcmp(a.at, b.at, sizeof(a.at)) || memcmp(a.position, b.position, sizeof(a.position)))
         fail(what);
      far_  = b.position[3] - b.position[2];
      near_ = b.position[2];
      if (word == VKR_PUSH_CLIP_BOTH ? b.clip[0] != far_ || b.clip[1] != near_
            : word ? (float)fabs(b.clip[0] - 2.0f * far_) > 1e-5f || b.clip[1] != 1.0f : b.clip[0] != 1.0f || b.clip[1] != 1.0f)
         fail("a clip distance");
      clipped_ += word && (b.clip[0] < 0.0f || b.clip[1] < 0.0f);
      compared++;
   }
}

static void random_stage(int *ops)
{
   int n = rnd(4) + 1, i;
   for (i = 0; i < 4; i++)
      ops[i] = -1;
   ops[0] = rnd(21);
   for (i = 1; i < n; i++)
      ops[i] = ((rnd(3) + 1) << 8) | rnd(21);
}

static void pixel(const vkr_shader_config *plain, const vkr_shader_config *folded)
{
   vkr_combiner_desc none;
   unsigned count = 0, i, k;
   const uint32_t *w;
   memset(&none, 0, sizeof(none));
   w = vkr_write_combiner(&module_, plain, &none, 1, &count);
   keep(0, w, count);
   w = vkr_write_combiner(&module_, folded, &none, 1, &count);
   keep(1, w, count);
   for (i = 0; i < T_RUNS; i++)
   {
      const int word = rnd(4) * VKR_PUSH_CULL_FRONT;
      int ops[16], gone;
      outputs a, b;
      parse(0);
      random_values();
      for (k = 0; k < 16 * 4; k++)
         in_[k / 4][k % 4] = rnd01();
      frag_[0] = (float)rnd(320) + 0.5f;
      frag_[1] = (float)rnd(240) + 0.5f;
      frag_[2] = rnd01();
      for (k = 0; k < 16; k++)
      {
         tex_[k][0] = tex_[k][1] = 32.0f;
         tex_[k][2] = tex_[k][3] = 1.0f / 32.0f;
      }
      for (k = 0; k < 4; k++)
         random_stage(&ops[k * 4]);
      memcpy(block_[1], ops, sizeof(ops));
      push(offsetof(vkr_push, flags) / 4, rnd(1 << 12) | (rnd(4) << VKR_CF_CYCLE_SHIFT));
      run(&a);
      parse(1);
      front_ = rnd(2);
      gone   = word & (front_ ? VKR_PUSH_CULL_FRONT : VKR_PUSH_CULL_BACK);
      push(offsetof(vkr_push, clip_enable) / 4, word);
      run(&b);
      if (b.dead != (a.dead || gone) || (!b.dead && memcmp(a.at, b.at, sizeof(a.at))))
         fail("a pixel of the generic program");
      culled_ += gone && !a.dead;
      compared++;
   }
}

int main(void)
{
   vkr_shader_config plain, folded;
   if (!spv_init(&module_))
      return 1;
   memset(&plain, 0, sizeof(plain));
   plain.noise_width  = 640;
   plain.noise_height = 580;
   plain.enable_lod   = 1;
   folded = plain;
   for (folded.folded = 1; folded.folded <= 2; folded.folded++)
   {
      vertex(&plain, &folded, VKR_VS_TRIANGLE, VKR_VS_TRIANGLE, "a triangle's vertex");
      vertex(&plain, &folded, VKR_VS_RECT, VKR_VS_RECT, "a rect's vertex");
      vertex(&plain, &folded, VKR_VS_SPECIAL, VKR_VS_SPECIAL, "a special program's vertex");
      vertex(&plain, &folded, VKR_VS_FXAA, VKR_VS_FXAA, "the filter's vertex");
      if (folded.folded == 2)
         vertex(&plain, &folded, VKR_VS_RECT, VKR_VS_TRIANGLE, "a rect's vertex through the triangles' shader");
      pixel(&plain, &folded);
   }
   spv_free(&module_);
   free(kept[0]);
   free(kept[1]);
   if (!culled_ || !clipped_)
      fail("nothing was culled, or nothing clipped");
   printf("gliden64 folded: %d wrong of %u; %u pixels culled, %u vertices beyond a plane\n", (int)failures, compared, culled_,
         clipped_);
   return failures != 0;
}
