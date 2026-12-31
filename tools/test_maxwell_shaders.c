/* The renderers' SPIR-V as Maxwell machine code (spv_maxwell.c): every
 * vertex shader, every special shader, the generic combiners and a run of
 * combiners' own ones of GLideN64, Glide64, Rice and glN64, each translated
 * and then run, the SPIR-V and the machine code both, by two interpreters
 * (spv_run.h, maxwell_run.h) on the same random inputs, uniforms and
 * textures: the results must be the same, and the waits the code gives the
 * GPU enough. The shader's header is held to what it reads and writes.
 *
 *   test_maxwell_shaders [combiners a renderer]
 *   test_maxwell_shaders --reference shader.spv shader.dksh ...
 *      runs what uam made of the same shaders instead: that is the check of
 *      the interpreter and of what it holds the code to
 *   test_maxwell_shaders --dump folder [combiners]
 *      writes each shader's machine code there, for a disassembler
 *
 * Built as test_drako3d_shaders, each goes through uam2 instead, as on the
 * Switch 2 (spv_drako3d.c): its bindings are held to the Switch's, and what
 * uam2 makes of it to be a module. Nothing here runs that GPU's code.
 *
 * C89. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_shaders.h"
#include "dx_quads.h"
#include "spv_parse.h"
#include "../Deko3dContext/spv_maxwell.h"
#include "../Deko3dContext/dk_renderer.h"
#ifdef TEST_DRAKO3D
#include "../Deko3dContext/spv_drako3d.h"
#endif
#include "../CombinerValues.h"
#include "../mupen64plus-video-glide64/src/Glitch64/glitch64_vk_shaders.h"
#include "RiceVkShaders.h"
#include "gln64VkShaders.h"

#define T_RUNS 24

static spv_module module_;
static void *scratch_;
static mxw_bindings bind_;
static unsigned checked_, failures_, most_ins_, most_gprs_, most_scratch_, ins_sum_, not_run_;
static uint32_t most_code_;
static float worst_;
static const char *dump_;

#define SPV_RUN_UNIT(binding) (binding)
#include "spv_run.h"

/* what the machine code is given: spv_run.h's inputs, uniforms and
 * textures, as the GPU and deko3d would hand them over */
static uint32_t uint_units_;     /* the textures of integers */
static const uint8_t image_units_[2] = { VKR_BIND_DEPTH_Z, VKR_BIND_DEPTH_DZ };
static uint32_t gives_const(unsigned slot, uint32_t offset);
static float gives_attr(unsigned address, unsigned mode);
static void gives_fetch(unsigned unit, int x, int y, int level, void *out);
static void gives_size(unsigned unit, int level, int32_t *out);
static float gives_load(unsigned image, int x, int y);
static void gives_store(unsigned image, int x, int y, const float *rgba);

#define MXR_LANES 1
#define MXR_CHECK
#define MXR_CONST(slot, offset) gives_const(slot, offset)
#define MXR_ATTR(lane, address, mode) gives_attr(address, mode)
#define MXR_SAMPLE(mask, unit, uv, mode, lod, rgba) sample_at((unit) & 15u, uv[0][0], uv[0][1], (mode) == 3 ? lod[0] : 0.0f, rgba[0])
#define MXR_FETCH(unit, x, y, level, out) gives_fetch(unit, x, y, level, out)
#define MXR_SIZE(unit, level, out) gives_size(unit, level, out)
#define MXR_LOAD(image, x, y) gives_load(image, x, y)
#define MXR_STORE(lane, image, x, y, rgba) gives_store(image, x, y, rgba)
#define MXR_SLOPE(value, along_y) slope(value, along_y)
#define MXR_SINE(x) coarse_sine(x)
#include "maxwell_run.h"

static mxr_op program_[MXR_MAX_OPS];

/* c0 is deko3d's own, c1 the module's, the uniform buffers are from c2 on */
static uint32_t gives_const(unsigned slot, uint32_t offset)
{
   uint32_t v = 0;
   if (slot < 2)
      return 0; /* (only uam's code: the handle of its storage buffer) */
   if (slot > 3 || offset / 4 >= 1024)
      mxr_break("a constant buffer there is none of", slot);
   else
      memcpy(&v, (const char*)block_[slot - 2] + offset, 4);
   return v;
}

static float gives_attr(unsigned address, unsigned mode)
{
   if (address >= 0x70 && address < 0x80)
      return address == 0x7c ? 1.0f / scale_ : frag_[(address - 0x70) / 4];
   if (address < 0x80 || address >= 0x180)
   {
      mxr_break("an attribute there is none of", address);
      return 0.0f;
   }
   /* with the perspective, what is interpolated is the value over w */
   return in_[(address - 0x80) / 16][(address / 4) & 3] / (mode == 1 ? scale_ : 1.0f);
}

static void gives_fetch(unsigned unit, int x, int y, int level, void *out)
{
   float rgba[4];
   uint32_t v[4];
   unsigned k;
   texel(unit & 15u, x, y, level, rgba);
   if ((uint_units_ >> (unit & 15u)) & 1u)
      for (k = 0; k < 4; k++)
         v[k] = (uint32_t)floor(rgba[k] * 65535.0f + 0.5f);
   else
      memcpy(v, rgba, sizeof(v));
   memcpy(out, v, sizeof(v));
}

static void gives_size(unsigned unit, int level, int32_t *out)
{
   out[0] = (int32_t)level_size(tex_[unit & 15u][0], (float)level);
   out[1] = (int32_t)level_size(tex_[unit & 15u][1], (float)level);
}

static float gives_load(unsigned image, int x, int y)
{
   float rgba[4];
   if (image > 1)
      mxr_break("an image there is none of", image);
   texel(image_units_[image & 1u], x, y, 0, rgba);
   return rgba[0];
}

static void gives_store(unsigned image, int x, int y, const float *rgba)
{
   unsigned u = image_units_[image & 1u];
   if (image > 1)
      mxr_break("an image there is none of", image);
   stored_[u][0] = (float)x;
   stored_[u][1] = (float)y;
   memcpy(&stored_[u][2], rgba, 4 * sizeof(float));
   stores_[u]++;
}

/* which words of a block are integers, by the module's own types */
static uint8_t whole_[2][1024];

static void find_ints(void)
{
   unsigned i, m, k;
   memset(whole_, 0, sizeof(whole_));
   for (i = 0; i < parsed_.n_vars; i++)
   {
      uint32_t v = parsed_.vars[i], sc = parsed_.ids[v].a;
      const spvp_struct_info *s;
      if (sc != SPVP_SC_UNIFORM && sc != SPVP_SC_PUSH_CONSTANT)
         continue;
      s = spvp_struct(&parsed_, spvp_pointee(&parsed_, v));
      for (m = 0; s && m < s->count; m++)
      {
         uint32_t t = s->member_type[m], e = parsed_.ids[t].kind == SPVP_TYPE_ARRAY ? parsed_.ids[t].a : t;
         if (parsed_.ids[e].scalar != SPVP_FLOAT)
            for (k = 0; k < spvp_type_size(&parsed_, t) / 4; k++)
               if (s->offset[m] / 4 + k < 1024)
                  whole_[sc == SPVP_SC_PUSH_CONSTANT][s->offset[m] / 4 + k] = 1;
      }
   }
}

/* A generic combiner is given a combiner: random words would index what is
 * not there */
static int ops_[16], flags_, has_ops_;

static void random_inputs(int pixel)
{
   unsigned i, k, b;
   for (i = 0; i < 16; i++)
      for (k = 0; k < 4; k++)
         in_[i][k] = rnd(4) ? rnd01() * (pixel ? 1.0f : 4.0f) : (float)rnd(3);
   if (pixel)
   {
      /* w, that the vertex has its shade times: never 0. Its place differs,
       * and is a coordinate's in some */
      in_[3][0] = in_[3][1] = in_[4][1] = 0.25f + 0.75f * rnd01();
      for (k = 0; k < 4; k++)
         in_[0][k] *= in_[3][0];
   }
   if (!pixel)
      in_[0][3] = 0.25f + 3.0f * rnd01();
   frag_[0] = (float)rnd(640) + 0.5f;
   frag_[1] = (float)rnd(480) + 0.5f;
   frag_[2] = rnd01();
   scale_   = 0.5f + 4.0f * rnd01();
   for (i = 0; i < 16; i++)
   {
      tex_[i][0] = (float)(1 << (3 + rnd(5)));
      tex_[i][1] = (float)(1 << (3 + rnd(5)));
      tex_[i][2] = 1.0f / tex_[i][0];
      tex_[i][3] = 1.0f / tex_[i][1];
   }
   for (b = 0; b < 2; b++)
      for (i = 0; i < 1024; i++)
      {
         int32_t v = b ? rnd(1 << 12) : rnd(i >= 28 && i < 36 ? 4 : 6);
         float   f = rnd01() * (rnd(8) ? 1.0f : 3.0f);
         if (whole_[b][i])
            memcpy(&block_[b][i], &v, 4);
         else
            block_[b][i] = f;
      }
   if (has_ops_)
   {
      memcpy(block_[1], ops_, sizeof(ops_));
      memcpy(&block_[1][16], &flags_, 4);
   }
}

static int close_to(float a, float b, float tolerance)
{
   float d = (float)fabs(a - b), m = (float)fabs(a);
   if (!(a == a) || m > 1.0e30f)
      return 1; /* (nothing the renderer would show: divided by nothing) */
   d /= m > 1.0f ? m : 1.0f;
   if (d > worst_ && d < tolerance)
      worst_ = d;
   return d < tolerance;
}

static void write_file(const char *name, const void *data, size_t bytes)
{
   FILE *f = fopen(name, "wb");
   if (f)
   {
      fwrite(data, 1, bytes, f);
      fclose(f);
   }
}

static void refuse(const uint32_t *words, unsigned count, const mxw_shader *sh, const char *what, const char *why)
{
   printf("FAIL %s: %s\n", what, why);
   if (!failures_++)
   {
      write_file("maxwell_failed.spv", words, count * 4u);
      if (sh)
         write_file("maxwell_failed.bin", sh->mxw_code + 0x80, sh->mxw_code_size - 0x80);
   }
}

static uint32_t uint_units(void)
{
   uint32_t units = 0;
   unsigned i;
   for (i = 0; i < parsed_.n_vars; i++)
   {
      uint32_t v = parsed_.vars[i], t = spvp_pointee(&parsed_, v);
      if (parsed_.ids[v].a == SPVP_SC_UNIFORM_CONSTANT && parsed_.ids[t].kind == SPVP_TYPE_SAMPLED_IMAGE
            && parsed_.ids[parsed_.ids[t].a].scalar == SPVP_UINT)
         units |= 1u << (parsed_.deco[v].binding & 31u);
   }
   return units;
}

static unsigned bits_at(const uint32_t *w, unsigned bit, unsigned n) { return (w[bit / 32] >> (bit % 32)) & ((1u << n) - 1u); }

/* the shader program header, against the module: what it reads and writes
 * must be in its maps, or the GPU does not hand it over */
static const char *header_wrong(const uint32_t *section, const uint32_t *control)
{
   const uint32_t *h = section + 12;
   int pixel = parsed_.stage == 4;
   unsigned i, k;
   if (control[0] != 0x48534b44u || control[1] != 24 || control[2] != 256 || control[4] != 24 || control[5] != 1)
      return "the DKSH's header is not right";
   if (control[6] != (pixel ? 1u : 0u) || control[7] != 0x30 || control[8] < 4 || control[8] > 255)
      return "the program's header is not right";
   if ((h[0] & 31u) != (pixel ? 2u : 1u) || ((h[0] >> 5) & 31u) != 3 || ((h[0] >> 10) & 15u) != (pixel ? 5u : 1u))
      return "the shader's header is not right";
   if (control[11] != (h[1] & 0xffffffu) * 32)
      return "the scratch memory is not what the shader's header says";
   for (i = 0; i < parsed_.n_vars; i++)
   {
      uint32_t v = parsed_.vars[i];
      const spvp_id *s = &parsed_.ids[v];
      unsigned n = s->comps ? s->comps : 1, loc = parsed_.deco[v].location;
      int bi = (s->flags & SPVP_F_HAS_BUILTIN) ? (int)parsed_.deco[v].builtin : -1;
      if (s->a == SPVP_SC_OUTPUT && !pixel && bi < 0)
      {
         if (bits_at(h, 54 * 8 + 16 * (loc / 4) + 4 * (loc % 4), 4) != (1u << n) - 1u)
            return "an output is not in the header's map";
      }
      else if (s->a == SPVP_SC_OUTPUT && !pixel && bi == SPVP_BI_POSITION && bits_at(h, 53 * 8 + 4, 4) != 15)
         return "the position is not in the header's map";
      else if (s->a == SPVP_SC_OUTPUT && !pixel && bi == SPVP_BI_CLIP_DISTANCE && bits_at(h, 72 * 8, 8) != 1)
         return "the clip distance is not in the header's map";
      else if (s->a == SPVP_SC_OUTPUT && pixel && bi == SPVP_BI_FRAG_DEPTH && h[19] != 2)
         return "the depth is not in the header's map";
      else if (s->a == SPVP_SC_OUTPUT && pixel && bi < 0 && ((h[18] >> 4 * loc) & 15u) != 15)
         return "a colour is not in the header's map";
      else if (s->a == SPVP_SC_INPUT && bi < 0 && s->last_use)
         for (k = 0; k < n; k++)
         {
            unsigned way = !pixel ? bits_at(h, 24 * 8 + 4 * loc + k, 1) : bits_at(h, 24 * 8 + 8 * loc + 2 * k, 2);
            unsigned want = !pixel ? 1 : (s->flags & SPVP_F_FLAT) || s->scalar != SPVP_FLOAT ? 1
               : (s->flags & SPVP_F_NOPERSPECTIVE) ? 3 : 2;
            if (way != want)
               return "an input is not in the header's map";
         }
   }
   return NULL;
}

/* what both gave, against each other. 0: not run */
static int compare_some(const uint32_t *section, unsigned bytes, char *why, unsigned *off)
{
   unsigned run, i, k, n_ops = mxr_program(section, bytes, program_);
   int pixel = parsed_.stage == 4;
   uint_units_ = uint_units();
   *off = 0;
   for (run = 0; run < T_RUNS; run++)
   {
      int gone, gone_m;
      float want_stored[16][6];
      int   want_stores[16];
      unsigned color = 0, wrong = 0;
      random_inputs(pixel);
      gone = run_spirv();
      memcpy(want_stored, stored_, sizeof(want_stored));
      memcpy(want_stores, stores_, sizeof(want_stores));
      memset(stores_, 0, sizeof(stores_));
      gone_m = mxr_run(program_, n_ops, 1);
      if (!gone_m)
         gone_m = mxr_lane_[0].gone == 1;
      if (gone_m < 0)
      {
         sprintf(why, "%s", mxr_broken_);
         return 0;
      }
      if (gone != gone_m)
      {
         (*off)++;
         sprintf(why, "killed %d and %d", gone, gone_m);
         continue;
      }
      if (gone)
         continue;
      for (i = 0; i < 16; i++)
      {
         if (want_stores[i] != stores_[i])
         {
            (*off)++;
            sprintf(why, "image %u stored to %d times and not %d", i, stores_[i], want_stores[i]);
         }
         else if (want_stores[i])
            for (k = 0; k < 6; k++)
               if (!close_to(want_stored[i][k], stored_[i][k], 0.002f))
               {
                  (*off)++;
                  sprintf(why, "image %u was stored %g and not %g", i, stored_[i][k], want_stored[i][k]);
                  break;
               }
      }
      for (i = 0; i < parsed_.n_vars; i++)
      {
         uint32_t v = parsed_.vars[i];
         const spvp_id *s = &parsed_.ids[v];
         int bi = (s->flags & SPVP_F_HAS_BUILTIN) ? (int)parsed_.deco[v].builtin : -1;
         if (s->a == SPVP_SC_OUTPUT && pixel && bi < 0)
            color |= 1u << parsed_.deco[v].location;
      }
      for (i = 0; i < parsed_.n_vars; i++)
      {
         uint32_t v = parsed_.vars[i];
         const spvp_id *s = &parsed_.ids[v];
         float want, got = 0.0f;
         unsigned n = s->comps ? s->comps : 1, loc = parsed_.deco[v].location, colors = 0, below = 0;
         int bi = (s->flags & SPVP_F_HAS_BUILTIN) ? (int)parsed_.deco[v].builtin : -1;
         if (s->a != SPVP_SC_OUTPUT)
            continue;
         if (bi == SPVP_BI_CLIP_DISTANCE)
            n = 1;
         for (k = 0; k < 8; k++)
         {
            colors += (color >> k) & 1u;
            if (k < loc)
               below += (color >> k) & 1u;
         }
         for (k = 0; k < n; k++)
         {
            unsigned at;
            want = elements_[first_element_[v]].w[k].f;
            if (bi == SPVP_BI_FRAG_DEPTH)
               want = want > 1.0f ? 1.0f : (want > 0.0f ? want : 0.0f);
            if (pixel)
            {
               at  = bi == SPVP_BI_FRAG_DEPTH ? colors * 4 + 1 : below * 4 + k;
               got = mxr_lane_[0].r[at].f;
               if (!mxr_set_[at])
               {
                  sprintf(why, "colour %u.%c is never written", loc, "xyzw"[k]);
                  return 0;
               }
            }
            else
            {
               at = (bi == SPVP_BI_POSITION ? 0x70u : bi == SPVP_BI_CLIP_DISTANCE ? 0x2c0u : 0x80u + 16 * loc) / 4 + k;
               got = mxr_lane_[0].out[at];
               if (!mxr_lane_[0].wrote[at])
               {
                  sprintf(why, "output %u.%c is never written", loc, "xyzw"[k]);
                  return 0;
               }
            }
            if (!close_to(want, got, 0.002f))
            {
               sprintf(why, "output %u.%c is %g and not %g", loc, "xyzw"[k], got, want);
               wrong = 1;
               break;
            }
         }
      }
      *off += wrong; /* (a run, however many of its outputs) */
   }
   return 1;
}

/* A whole texture coordinate is where two texels meet, and a rounding away
 * it is the other: some runs differ so. More than a few by chance: looked
 * at for longer, where a wrong shader is as wrong. */
static int compare_runs(const uint32_t *section, unsigned bytes, char *why, unsigned *off)
{
   unsigned i, more, sum = 0;
   if (!compare_some(section, bytes, why, off))
      return 0;
   if (*off <= T_RUNS / 10)
      return 1;
   for (i = 0; i < 8; i++)
   {
      if (!compare_some(section, bytes, why, &more))
         return 0;
      sum += more;
   }
   *off = (sum + 7) / 8;
   return 1;
}

#ifdef TEST_DRAKO3D
static uint32_t slot_of(const void *user, enum dk2_kind kind, uint32_t set, uint32_t binding)
{
   const mxw_bindings *b = (const mxw_bindings*)user;
   (void)set;
   return kind == DK2_PUSH ? b->mxw_push_ubo : kind == DK2_UNIFORM ? b->mxw_ubo[binding]
      : kind == DK2_IMAGE ? b->mxw_image[binding] : binding;
}
#endif

static void check(const uint32_t *words, unsigned count, const char *what)
{
   mxw_shader sh;
   unsigned off;
   const char *wrong;
   char why[200];

   checked_++;
   if (!words)
   {
      printf("FAIL %s: SPIR-V did not fit\n", what);
      failures_++;
      return;
   }
   if (mxw_from_spirv(scratch_, words, count, &bind_, &sh))
   {
      sprintf(why, "not translated (refused at line %d)", mxw_refused_at(scratch_));
      refuse(words, count, NULL, what, why);
      return;
   }
#ifdef TEST_DRAKO3D
   {
      dk2_shader two;
      char why2[200];
      if (!dk2_from_spirv(words, count, slot_of, &bind_, &two, why2, sizeof(why2)))
      {
         refuse(words, count, NULL, what, why2);
         return;
      }
      /* (the Switch's say what is read, which may be less than is bound) */
      if ((sh.mxw_textures & ~two.dk2_textures) || (sh.mxw_images & ~two.dk2_images)
            || (two.dk2_code_size & (MXW_ALIGN - 1)) || !two.dk2_code_size)
         refuse(words, count, NULL, what, "other bindings than the Switch's, or no code");
      if (two.dk2_warp_scratch > most_scratch_)
         most_scratch_ = two.dk2_warp_scratch;
      if (two.dk2_code_size > most_code_)
         most_code_ = two.dk2_code_size;
      dk2_free(&two);
      return;
   }
#endif
   ins_sum_ += sh.mxw_instructions;
   if (sh.mxw_instructions > most_ins_)
      most_ins_ = sh.mxw_instructions;
   if (sh.mxw_gprs > most_gprs_)
      most_gprs_ = sh.mxw_gprs;
   if (sh.mxw_warp_scratch > most_scratch_)
      most_scratch_ = sh.mxw_warp_scratch;
   if (sh.mxw_code_size > most_code_)
      most_code_ = sh.mxw_code_size;
   if (dump_)
   {
      char name[600];
      sprintf(name, "%.500s/%04u.bin", dump_, checked_ - 1);
      write_file(name, sh.mxw_code + 0x80, sh.mxw_code_size - 0x80);
      sprintf(name, "%.500s/%04u.dksh", dump_, checked_ - 1);
      {
         FILE *f = fopen(name, "wb");
         if (f)
         {
            fwrite(sh.mxw_control, 1, MXW_CONTROL_SIZE, f);
            fwrite(sh.mxw_code, 1, sh.mxw_code_size, f);
            fclose(f);
         }
      }
   }
   spvp_parse(&parsed_, words, count);
   find_ints();
   wrong = header_wrong((const uint32_t*)sh.mxw_code, (const uint32_t*)sh.mxw_control);
   if (wrong)
   {
      refuse(words, count, &sh, what, wrong);
      return;
   }
   /* (values on an edge that round to its other side) */
   if (!compare_runs((const uint32_t*)sh.mxw_code, sh.mxw_code_size, why, &off) || off > T_RUNS / 10)
      refuse(words, count, &sh, what, why);
}

static uint32_t *read_file(const char *name, unsigned *bytes)
{
   FILE *f = fopen(name, "rb");
   uint32_t *d;
   long n;
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   n = ftell(f);
   fseek(f, 0, SEEK_SET);
   d = (uint32_t*)malloc((size_t)n + 4);
   if (d)
      *bytes = (unsigned)fread(d, 1, (size_t)n, f);
   fclose(f);
   return d;
}

static void reference(const char *spv, const char *dksh)
{
   unsigned n_spv = 0, n_dksh = 0, off, k;
   uint32_t *s = read_file(spv, &n_spv), *d = read_file(dksh, &n_dksh);
   char why[200];
   checked_++;
   if (!s || !d || spvp_parse(&parsed_, s, n_spv / 4))
   {
      printf("FAIL %s: not read\n", spv);
      failures_++;
   }
   else
   {
      const char *wrong;
      find_ints();
      /* (should it be one that draws any combiner) */
      has_ops_ = 1;
      for (k = 0; k < 16; k++)
         ops_[k] = rnd(8);
      flags_ = rnd(1 << 8);
      wrong = header_wrong(d + d[2] / 4, d);
      /* (it leaves out the inputs nothing comes of) */
      if (wrong && !strstr(wrong, "input"))
         printf("note %s: %s\n", dksh, wrong);
      if (!compare_runs(d + d[2] / 4, d[3], why, &off))
      {
         if (strstr(why, "not known"))
         {
            printf("not run %s: %s\n", dksh, why);
            not_run_++;
         }
         else
            refuse(s, n_spv / 4, NULL, dksh, why);
      }
      else if (off > T_RUNS / 10)
         refuse(s, n_spv / 4, NULL, dksh, why);
   }
   free(s);
   free(d);
}

/* as test_dx_shaders.c */
static void random_stage(int *ops)
{
   int n = rnd(4) + 1, i;
   for (i = 0; i < 4; i++)
      ops[i] = -1;
   if (rnd(4) == 0)
   {
      ops[0] = (4 << 8) | rnd(21);
      ops[1] = rnd(21);
      ops[2] = rnd(21);
      return;
   }
   ops[0] = rnd(21);
   for (i = 1; i < n; i++)
      ops[i] = ((rnd(3) + 1) << 8) | rnd(21);
}

int main(int argc, char **argv)
{
   vkr_shader_config cfg;
   unsigned count = 0, bits;
   const uint32_t *words;
   char what[80];
   int  i, k, randoms = 200;

   memset(&bind_, MXW_NONE, sizeof(bind_));
   bind_.mxw_ubo[VKR_BIND_VALUES]     = 0;
   bind_.mxw_push_ubo                 = 1;
   bind_.mxw_image[VKR_BIND_DEPTH_Z]  = 0;
   bind_.mxw_image[VKR_BIND_DEPTH_DZ] = 1;

   if (argc > 1 && !strcmp(argv[1], "--reference"))
   {
      for (i = 2; i + 1 < argc; i += 2)
         reference(argv[i], argv[i + 1]);
      printf("%s: %u of uam's shaders run, %u not, %u wrong\n", failures_ ? "FAIL" : "ok", checked_ - not_run_, not_run_, failures_);
      return failures_ != 0;
   }
   if (argc > 2 && !strcmp(argv[1], "--dump"))
   {
      dump_ = argv[2];
      argc -= 2;
      argv += 2;
   }
   if (argc > 1)
      randoms = atoi(argv[1]);
   if (!spv_init(&module_) || !(scratch_ = malloc(mxw_scratch_size())))
      return 1;

   words = glitch64_vk_vertex(&module_, &count);
   check(words, count, "glitch64 vertex");
   words = glitch64_vk_fragment(&module_, 1, NULL, &count);
   check(words, count, "glitch64 depth image");
   words = rice_vk_vertex(&module_, &count);
   check(words, count, "rice vertex");
   words = gln64_vk_vertex(&module_, 0, &count);
   check(words, count, "gln64 vertex");
   words = gln64_vk_vertex(&module_, 1, &count);
   check(words, count, "gln64 vertex, zhack");

   for (i = 0; i < randoms; i++)
   {
      int key[G64VK_KEY_WORDS];
      for (k = 0; k < 16; k++)
         key[k] = rnd(GLITCH64_IN_COUNT);
      key[16] = rnd(1 << 10) & ~G64VK_COPY;
      if (i % 8 == 0)
      {
         /* the one that draws any combiner, drawing this one */
         has_ops_ = 1;
         memcpy(ops_, key, sizeof(ops_));
         flags_ = key[16];
         words = glitch64_vk_fragment(&module_, 0, NULL, &count);
         check(words, count, "glitch64 combiner");
         has_ops_ = 0;
      }
      sprintf(what, "glitch64 own combiner %d", i);
      words = glitch64_vk_fragment(&module_, 0, key, &count);
      check(words, count, what);
   }
   for (i = 0; i < randoms; i++)
   {
      int key[GLN64_VK_KEY];
      for (k = 0; k < 16; k++)
         key[k] = rnd(GLN64_VK_INPUTS);
      key[16] = rnd(1 << 10);
      if (i % 8 == 0)
      {
         has_ops_ = 1;
         memcpy(ops_, key, sizeof(ops_));
         flags_ = key[16];
         words = gln64_vk_fragment(&module_, flags_ & GLN64_VK_3POINT, &count);
         check(words, count, "gln64 combiner");
         has_ops_ = 0;
      }
      sprintf(what, "gln64 own combiner %d", i);
      words = gln64_vk_fragment_own(&module_, key, &count);
      check(words, count, what);
   }
   for (i = 0; i < randoms; i++)
   {
      int key[RICE_VK_KEY];
      for (k = 0; k < 16; k++)
         key[k] = rnd(2 * RICE_VK_INPUTS);
      key[16] = rnd(1 << 8) | (rnd(2) ? RICE_VK_FOG : 0) | (rnd(2) ? RICE_VK_ALPHA : 0);
      if (i % 8 == 0)
      {
         has_ops_ = 1;
         memcpy(ops_, key, sizeof(ops_));
         flags_ = key[16];
         words = rice_vk_fragment(&module_, &count);
         check(words, count, "rice combiner");
         has_ops_ = 0;
      }
      sprintf(what, "rice own combiner %d", i);
      words = rice_vk_fragment_own(&module_, key, &count);
      check(words, count, what);
   }

   memset(&cfg, 0, sizeof(cfg));
   cfg.noise_width  = 640;
   cfg.noise_height = 580;
   for (i = 0; i < randoms * 2; i++)
   {
      vkr_combiner_desc desc;
      memset(&desc, 0, sizeof(desc));
      for (k = 0; k < 4; k++)
         random_stage(&desc.ops[k * 4]);
      desc.flags = rnd(1 << 12) | (rnd(4) << VKR_CF_CYCLE_SHIFT);
      cfg.legacy_blending      = rnd(2);
      cfg.noise                = rnd(2);
      cfg.fragment_depth_write = rnd(2);
      cfg.n64_depth_compare    = rnd(3) == 0;
      /* (a multisampled image is read as its resolve) */
      cfg.ms_resolved          = 1;
      cfg.msaa                 = rnd(2) ? 4 : 0;
      cfg.enable_lod           = rnd(2);
      cfg.filter_mode          = rnd(4);
      cfg.three_point          = (cfg.filter_mode & 1) == 0;
      if (i % 8 == 0)
      {
         vkr_combiner_desc none;
         memset(&none, 0, sizeof(none));
         has_ops_ = 1;
         memcpy(ops_, desc.ops, sizeof(ops_));
         flags_ = desc.flags;
         sprintf(what, "generic combiner %d", i);
         words = vkr_write_combiner(&module_, &cfg, &none, 1, &count);
         check(words, count, what);
         has_ops_ = 0;
      }
      sprintf(what, "combiner %d", i);
      words = vkr_write_combiner(&module_, &cfg, &desc, 0, &count);
      check(words, count, what);
   }
   for (k = 0; k < VKR_VS_COUNT; k++)
   {
      sprintf(what, "vertex %d", k);
      words = vkr_write_vertex(&module_, &cfg, k, &count);
      check(words, count, what);
   }
   for (bits = 0; bits < 8; bits++)
   {
      cfg.n64_depth_compare    = (bits & 4) != 0;
      cfg.fragment_depth_write = (bits & 1) != 0;
      cfg.three_point          = (bits & 2) != 0;
      for (k = 0; k < VKR_FS_COUNT; k++)
      {
         sprintf(what, "special %d bits %u", k, bits);
         words = vkr_write_special(&module_, &cfg, k, &count);
         check(words, count, what);
      }
   }
   for (k = 0; k < DXQ_COUNT; k++)
   {
      /* (the two that resolve samples have none to resolve) */
      if (k == DXQ_FS_DEPTH_RESOLVE || k == DXQ_FS_COLOR_RESOLVE)
         continue;
      sprintf(what, "quad shader %d", k);
      words = dxq_write(&module_, k, 1, &count);
      check(words, count, what);
   }

   spv_free(&module_);
   free(scratch_);
   if (most_scratch_ > DKR_CLIENT_SCRATCH)
   {
      printf("FAIL %u bytes of scratch memory a warp, DKR_CLIENT_SCRATCH has %u\n", most_scratch_, DKR_CLIENT_SCRATCH);
      failures_++;
   }
   if (failures_)
   {
      printf("maxwell shaders: %u of %u failed\n", failures_, checked_);
      return 1;
   }
#ifdef TEST_DRAKO3D
   printf("drako3d shaders: uam2 takes all %u; %u bytes of code at most, %u of scratch a warp\n",
         checked_, (unsigned)most_code_, most_scratch_);
   return 0;
#endif
   printf("maxwell shaders: %u do what their SPIR-V does (within %g); %u instructions on average, %u at most, "
         "%u registers, %u bytes of code, %u of scratch a warp\n",
         checked_, worst_, ins_sum_ / checked_, most_ins_, most_gprs_, (unsigned)most_code_, most_scratch_);
   return 0;
}
