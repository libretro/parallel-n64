/* The renderers' SPIR-V as Metal libraries (spv_air.c, air_writer.c): every
 * vertex shader, every special shader, the generic combiners and a run of
 * combiners' own ones of GLideN64, Glide64, Rice and glN64, each translated
 * and then run, the SPIR-V by an interpreter (spv_run.h) and the AIR as this
 * machine's code (tools/metal/air_native.py, which takes the library apart
 * as Metal would and has LLVM check it), on the same random inputs, uniforms
 * and textures: the results must be the same. The storage images of the N64
 * depth compare are colours the pixel has and is given.
 *
 *   test_air_shaders [combiners a renderer] [folder for the libraries]
 *
 * It needs python3 and an LLVM of 14 to 18. Whether Apple's Metal takes
 * them only shows on a Mac: tools/test_air_metal.c, on the same folder.
 *
 * C89, and dlopen. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dlfcn.h>
#include <sys/stat.h>

#include "vk_shaders.h"
#include "dx_quads.h"
#include "spv_parse.h"
#include "../MetalContext/spv_air.h"
#include "../mupen64plus-video-glide64/src/Glitch64/glitch64_vk_shaders.h"
#include "RiceVkShaders.h"
#include "gln64VkShaders.h"
#include "metal/mtlsim.h"

#define T_RUNS  24
#define T_BATCH 48

static spv_module module_;
static void *scratch_;
static unsigned checked_, failures_, compared_, killed_, stored_all_, kept_;
static size_t most_bytes_, bytes_sum_;
static float worst_;
static const char *folder_ = "air-shaders";

#define SPV_RUN_UNIT(binding) (binding)
#include "spv_run.h"

/* the shaders of a batch: made first, then compiled together, then run */
typedef struct job
{
   char      what[64], file[256];
   uint32_t *words;
   unsigned  count;
   int       has_ops, ops[16], flags;
} job;
static job jobs_[T_BATCH];
static unsigned n_jobs_, n_files_;
static int ops_[16], flags_, has_ops_;

/* ---- what the AIR is given ---- */

static char  units_[16];     /* a texture is its place here: a binding */
static int   gone_;
static float flip_[4];

static unsigned unit_of(const void *texture) { return (unsigned)((const char*)texture - units_); }

void mtlsim_error(const char *fmt, ...) { (void)fmt; }
void mtlsim_expect(_Bool is)
{
   if (!is)
   {
      printf("FAIL a sample with an offset\n");
      failures_++;
   }
}
void mtlsim_discard(void) { gone_ = 1; }
float mtlsim_sine(float x) { return coarse_sine(x); }
float mtlsim_derivative(int down, float x) { return slope(x, down); }
void mtlsim_sample(const void *texture, const void *sampler, float u, float v, int has_level, float level, void *out)
{
   if (sampler != texture)
   {
      printf("FAIL a texture sampled with another's sampler\n");
      failures_++;
   }
   sample_at(unit_of(texture), u, v, has_level ? level : 0.0f, (float*)out);
}
static uint32_t uint_units_;
void mtlsim_read(const void *texture, int x, int y, int level, int sample, void *out)
{
   const unsigned unit = unit_of(texture);
   float rgba[4];
   uint32_t v[4];
   unsigned k;
   texel(unit, x, y, level + sample, rgba);
   memcpy(v, rgba, sizeof(v));
   if ((uint_units_ >> unit) & 1u)
      for (k = 0; k < 4; k++)
         v[k] = (uint32_t)floor(rgba[k] * 65535.0f + 0.5f);
   memcpy(out, v, sizeof(v));
}
int mtlsim_size(const void *texture, int side, int level) { return (int)level_size(tex_[unit_of(texture)][side], (float)level); }

/* which words of a block are integers, by the module's own types */
static uint8_t whole_[2][1024];

static void find_ints(void)
{
   unsigned i, m, k;
   memset(whole_, 0, sizeof(whole_));
   uint_units_ = 0;
   for (i = 0; i < parsed_.n_vars; i++)
   {
      const uint32_t v = parsed_.vars[i], sc = parsed_.ids[v].a, t = spvp_pointee(&parsed_, v);
      const spvp_struct_info *s;
      if (sc == SPVP_SC_UNIFORM_CONSTANT && parsed_.ids[parsed_.ids[t].a].scalar == SPVP_UINT)
         uint_units_ |= 1u << parsed_.deco[v].binding;
      if (sc != SPVP_SC_UNIFORM && sc != SPVP_SC_PUSH_CONSTANT)
         continue;
      s = spvp_struct(&parsed_, t);
      for (m = 0; s && m < s->count; m++)
      {
         const uint32_t mt = s->member_type[m], e = parsed_.ids[mt].kind == SPVP_TYPE_ARRAY ? parsed_.ids[mt].a : mt;
         if (parsed_.ids[e].scalar != SPVP_FLOAT)
            for (k = 0; k < spvp_type_size(&parsed_, mt) / 4; k++)
               if (s->offset[m] / 4 + k < 1024)
                  whole_[sc == SPVP_SC_PUSH_CONSTANT][s->offset[m] / 4 + k] = 1;
      }
   }
}

static void random_inputs(const job *j, int pixel)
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
   flip_[0] = rnd(2) ? 1.0f : -1.0f;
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
         const int32_t v = b ? rnd(1 << 12) : rnd(i >= 28 && i < 36 ? 4 : 6);
         const float   f = rnd01() * (rnd(8) ? 1.0f : 3.0f);
         if (whole_[b][i])
            memcpy(&block_[b][i], &v, 4);
         else
            block_[b][i] = f;
      }
   /* A generic combiner is given a combiner: random words would index what
    * is not there */
   if (j->has_ops)
   {
      memcpy(block_[1], j->ops, sizeof(j->ops));
      memcpy(&block_[1][16], &j->flags, 4);
   }
}

static int close_to(float a, float b)
{
   float d = (float)fabs(a - b), m = (float)fabs(a);
   if (!(a == a) || m > 1.0e30f)
      return 1; /* (nothing the renderer would show: divided by nothing) */
   d /= m > 1.0f ? m : 1.0f;
   if (d > worst_ && d < 0.002f)
      worst_ = d;
   return d < 0.002f;
}

/* what the pixel has in a colour attachment above the first: the texel of
 * the storage image that is one, as the interpreter reads it */
static void pixel_has(int index, float *rgba)
{
   texel((unsigned)(VKR_BIND_DEPTH_Z + index - 1), (int)frag_[0], (int)frag_[1], 0, rgba);
   rgba[1] = rgba[2] = 0.0f;
   rgba[3] = 1.0f;
}

/* one shader, both ways; what is wrong in @why, or 0 */
static int run_both(const job *j, const mtlsim_function_t *f, char *why)
{
   const int pixel = parsed_.stage == 4;
   unsigned run, i, k;
   for (run = 0; run < T_RUNS; run++)
   {
      float given[24][4], got[16][4];
      const void *res[40];
      unsigned nin = 0, nres = 0, seen = 0;
      int gone;
      random_inputs(j, pixel);
      memset(stores_, 0, sizeof(stores_));
      gone = run_spirv();
      memset(given, 0, sizeof(given));
      memset(got, 0, sizeof(got));
      for (i = 0; i < f->num_args; i++)
      {
         const mtlsim_arg_t *a = &f->args[i];
         switch (a->kind)
         {
            case MTLSIM_VERTEX_INPUT: memcpy(given[nin++], in_[a->index], 16); break;
            case MTLSIM_VARYING:      memcpy(given[nin++], in_[atoi(a->name + 9)], 16); break; /* user(locnN) */
            case MTLSIM_POSITION:     memcpy(given[nin++], frag_, 12); break;
            case MTLSIM_COLOR:        pixel_has(a->index, given[nin++]); break;
            case MTLSIM_BUFFER:
               res[nres++] = a->index == AIR_BUFFER_FLIP ? flip_ : block_[a->index == AIR_BUFFER_PUSH];
               break;
            default:                  res[nres++] = &units_[a->index + 1]; break;
         }
      }
      gone_ = 0;
      f->run(&given[0][0], (void *const*)res, &got[0][0]);
      if (gone != gone_)
      {
         sprintf(why, "killed %d and %d", gone, gone_);
         return 1;
      }
      if (gone)
      {
         killed_++;
         continue;
      }
      compared_++;
      for (i = 0; i < parsed_.n_vars; i++)
      {
         const uint32_t v = parsed_.vars[i];
         const spvp_id *s = &parsed_.ids[v];
         const int bi = (s->flags & SPVP_F_HAS_BUILTIN) ? (int)parsed_.deco[v].builtin : -1;
         unsigned n = s->comps ? s->comps : 1, o;
         if (s->a != SPVP_SC_OUTPUT)
            continue;
         if (bi == SPVP_BI_CLIP_DISTANCE)
            n = 1;
         for (o = 0; o < f->num_outs; o++)
         {
            const mtlsim_arg_t *a = &f->outs[o];
            if (bi == SPVP_BI_POSITION ? a->kind == MTLSIM_POSITION : bi == SPVP_BI_CLIP_DISTANCE ? a->kind == MTLSIM_CLIP
                  : bi == SPVP_BI_FRAG_DEPTH ? a->kind == MTLSIM_DEPTH
                  : pixel ? a->kind == MTLSIM_TARGET && a->index == (int)parsed_.deco[v].location
                  : a->kind == MTLSIM_VARYING && atoi(a->name + 9) == (int)parsed_.deco[v].location)
               break;
         }
         if (o == f->num_outs || (unsigned)f->outs[o].comps != n)
         {
            sprintf(why, "output %u is not among the results", parsed_.deco[v].location);
            return 1;
         }
         seen++;
         for (k = 0; k < n; k++)
         {
            float want = elements_[first_element_[v]].w[k].f;
            if (bi == SPVP_BI_POSITION && k == 1)
               want = -want * flip_[0];
            if (!close_to(want, got[o][k]))
            {
               sprintf(why, "output %u.%c is %g and not %g", parsed_.deco[v].location, "xyzw"[k], got[o][k], want);
               return 1;
            }
         }
      }
      for (i = 0; pixel && i < f->num_outs; i++)
      {
         const mtlsim_arg_t *a = &f->outs[i];
         const unsigned u = (unsigned)(VKR_BIND_DEPTH_Z + a->index - 1);
         float want[4];
         if (a->kind != MTLSIM_TARGET || !a->index)
            continue;
         seen++;
         stored_all_ += stores_[u] != 0;
         kept_ += stores_[u] == 0;
         if (stores_[u])
            memcpy(want, &stored_[u][2], sizeof(want));
         else
            pixel_has(a->index, want);
         for (k = 0; k < 4; k++)
            if (!close_to(want[k], got[i][k]))
            {
               sprintf(why, "colour %d.%c is %g and not %g", a->index, "xyzw"[k], got[i][k], want[k]);
               return 1;
            }
      }
      if (seen != f->num_outs)
      {
         sprintf(why, "it has %u results and not %u", f->num_outs, seen);
         return 1;
      }
   }
   return 0;
}

static void flush(void)
{
   static char line[T_BATCH * 260 + 512];
   char so[300], why[200];
   const mtlsim_function_t *functions;
   void *h;
   unsigned i;
   const char *python = getenv("PYTHON") ? getenv("PYTHON") : "python3";
   if (!n_jobs_)
      return;
   sprintf(so, "%s/batch.so", folder_);
   remove(so);
   sprintf(line, "%s tools/metal/air_native.py %s", python, so);
   for (i = 0; i < n_jobs_; i++)
      sprintf(line + strlen(line), " %s", jobs_[i].file);
   if (system(line) != 0)
   {
      printf("FAIL the AIR of one of %s to %s is refused\n", jobs_[0].file, jobs_[n_jobs_ - 1].file);
      failures_++;
      while (n_jobs_)
         free(jobs_[--n_jobs_].words);
      return;
   }
   sprintf(line, "./%s", so);
   h = dlopen(so[0] == '/' ? so : line, RTLD_NOW);
   functions = h ? (const mtlsim_function_t*)dlsym(h, "mtlsim_functions") : NULL;
   if (!functions)
   {
      printf("FAIL %s\n", dlerror());
      exit(1);
   }
   for (i = 0; i < n_jobs_; i++)
   {
      job *j = &jobs_[i];
      spvp_parse(&parsed_, j->words, j->count);
      find_ints();
      if (run_both(j, &functions[i], why))
      {
         printf("FAIL %s (%s): %s\n", j->what, j->file, why);
         failures_++;
      }
      free(j->words);
   }
   dlclose(h);
   remove(so);
   n_jobs_ = 0;
}

static void check(const uint32_t *words, unsigned count, const char *what)
{
   static air_blob blob, ios;
   job *j = &jobs_[n_jobs_];
   FILE *f;
   checked_++;
   if (!words)
   {
      printf("FAIL %s: SPIR-V did not fit\n", what);
      failures_++;
      return;
   }
   if (air_from_spirv(scratch_, words, count, AIR_IOS, &ios) || air_from_spirv(scratch_, words, count, AIR_MACOS, &blob))
   {
      printf("FAIL %s: not translated (refused at line %d)\n", what, air_refused_at(scratch_));
      if (!failures_++ && (f = fopen("air_failed.spv", "wb")) != NULL)
      {
         fwrite(words, 4, count, f);
         fclose(f);
      }
      return;
   }
   bytes_sum_ += blob.air_size;
   if (blob.air_size > most_bytes_)
      most_bytes_ = blob.air_size;
   sprintf(j->what, "%.63s", what);
   sprintf(j->file, "%s/%04u%s.metallib", folder_, n_files_, words && spvp_parse(&parsed_, words, count) == 0
         && parsed_.stage == 4 ? "f" : "v");
   n_files_++;
   if (!(f = fopen(j->file, "wb")) || fwrite(blob.air_data, 1, blob.air_size, f) != blob.air_size || fclose(f))
   {
      printf("FAIL cannot write %s\n", j->file);
      exit(1);
   }
   if (n_files_ % 16 == 1)
   {
      /* and some as an iPhone has them */
      char name[300];
      sprintf(name, "%s.ios", j->file);
      if ((f = fopen(name, "wb")) != NULL)
      {
         fwrite(ios.air_data, 1, ios.air_size, f);
         fclose(f);
      }
   }
   j->words = (uint32_t*)malloc(count * 4u);
   memcpy(j->words, words, count * 4u);
   j->count   = count;
   j->has_ops = has_ops_;
   memcpy(j->ops, ops_, sizeof(ops_));
   j->flags   = flags_;
   if (++n_jobs_ == T_BATCH)
      flush();
}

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
   char what[64];
   int i, k, randoms = argc > 1 ? atoi(argv[1]) : 24;

   if (argc > 2)
      folder_ = argv[2];
   mkdir(folder_, 0777);
   if (!spv_init(&module_) || !(scratch_ = malloc(air_scratch_size())))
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
      cfg.msaa                 = rnd(2) ? 4 : 0;
      cfg.n64_depth_compare    = rnd(2);
      cfg.enable_lod           = rnd(2);
      cfg.filter_mode          = rnd(4);
      cfg.three_point          = (cfg.filter_mode & 1) == 0;
      if (i % 6 == 0)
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
      cfg.fragment_depth_write = (bits & 1) != 0;
      cfg.three_point          = (bits & 2) != 0;
      cfg.n64_depth_compare    = (bits & 4) != 0;
      for (k = 0; k < VKR_FS_COUNT; k++)
      {
         sprintf(what, "special %d bits %u", k, bits);
         words = vkr_write_special(&module_, &cfg, k, &count);
         check(words, count, what);
      }
   }
   for (k = 0; k < DXQ_COUNT; k++)
   {
      sprintf(what, "quad shader %d", k);
      words = dxq_write(&module_, k, 4, &count);
      check(words, count, what);
   }
   flush();

   spv_free(&module_);
   free(scratch_);
   if (!stored_all_ || !kept_)
   {
      printf("FAIL no depth image was written, or none left as it was\n");
      failures_++;
   }
   if (failures_)
   {
      printf("AIR shaders: %u failures of %u\n", failures_, checked_);
      return 1;
   }
   printf("AIR shaders: %u do what their SPIR-V does (within %g) in %u runs, %u more discarded by both, "
         "%u depth images written and %u left; "
         "%u bytes a library on average, %u at most\n",
         checked_, worst_, compared_, killed_, stored_all_, kept_, (unsigned)(bytes_sum_ / checked_), (unsigned)most_bytes_);
   return 0;
}
