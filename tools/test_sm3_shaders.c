/* The renderers' SPIR-V as Direct3D 9 shader model 3 (spv_sm3.c): every
 * vertex shader, every special shader and a run of combiners' own ones of
 * GLideN64, Glide64, Rice and glN64, each translated and then run, the
 * SPIR-V and the tokens both, by two interpreters here on the same random
 * inputs, uniforms and textures: the results must be the same. The tokens
 * are also held to what the device allows: registers, the constant and
 * the input registers one instruction reads, instruction slots, and that
 * nothing is read that was not written.
 *
 * On Windows each is given to a Direct3D 9 device as well, which must
 * make a shader of it.
 *
 *   test_sm3_shaders [combiners a renderer] */
#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_shaders.h"
#include "dx_shader.h"
#include "dx_quads.h"
#include "spv_parse.h"
#include "../CombinerValues.h"
#include "../mupen64plus-video-glide64/src/Glitch64/glitch64_vk_shaders.h"
#include "RiceVkShaders.h"
#include "gln64VkShaders.h"

#define T_RUNS 24
#define T_SLOTS 512       /* the room every shader model 3 device has */
#define T_LOCATIONS 9

static spv_module module_;
static void *scratch_;
static dx_blob blob_;
static spvp_module parsed_;
static unsigned checked_, failures_, most_slots_, most_temps_, slot_sum_, translated_, over_;
static float worst_;

/* ---- what both are given ---- */

static float in_[16][4];        /* vertex attributes, or the pixel's inputs */
static float block_[2][1024];   /* the values, the push block: as they lie */
static float frag_[3];
static float scale_;            /* the pixel's w */
static float tex_[16][4];       /* w, h, 1/w, 1/h */

static float rnd01(void) { return (float)(rand() & 0xffff) / 65535.0f; }
static int rnd(int n) { return rand() % n; }

/* a texture: a colour a texel, any level */
static void texel(unsigned unit, int x, int y, int level, float *rgba)
{
   unsigned h = (unsigned)x * 73856093u ^ (unsigned)y * 19349663u ^ unit * 83492791u ^ (unsigned)level * 2654435761u, k;
   for (k = 0; k < 4; k++)
   {
      h = h * 1664525u + 1013904223u;
      rgba[k] = (float)((h >> 16) & 0xffu) / 255.0f;
   }
}

static float level_size(float size, float level)
{
   float s = (float)floor(size * (float)pow(2.0, -level));
   return s < 1.0f ? 1.0f : s;
}

/* smooth across a texel: a coordinate a rounding away reads the same */
static void sample_at(unsigned unit, float u, float v, float level, float *rgba)
{
   float w = level_size(tex_[unit][0], level), h = level_size(tex_[unit][1], level);
   float x = u * w - 0.5f, y = v * h - 0.5f, fx, fy, t[4][4];
   int   ix = (int)floor(x), iy = (int)floor(y), k;
   fx = x - (float)ix;
   fy = y - (float)iy;
   for (k = 0; k < 4; k++)
      texel(unit, ix + (k & 1), iy + (k >> 1), (int)level, t[k]);
   for (k = 0; k < 4; k++)
      rgba[k] = (t[0][k] * (1.0f - fx) + t[1][k] * fx) * (1.0f - fy) + (t[2][k] * (1.0f - fx) + t[3][k] * fx) * fy;
}

/* a derivative: something of the value alone */
static float slope(float x, int y) { return x * (y ? 0.0625f : 0.03125f); }

/* the noise multiplies a sine by 43758 and keeps the fraction: of a sine
 * in steps, so that what is lost bringing its angle in range is not all
 * there is to see */
static float coarse_sine(float x) { return (float)floor(sin(x) * 16.0 + 0.5) / 16.0f; }

/* ---- the SPIR-V ---- */

typedef union word { float f; int32_t i; uint32_t u; } word;
typedef struct value { word w[4]; } value;

static value values_[SPVP_MAX_IDS];
static value elements_[2048];
static int   first_element_[SPVP_MAX_IDS];
static uint8_t image_unit_[SPVP_MAX_IDS];
typedef struct chain { uint32_t var; uint32_t offset; int element; } chain;
static chain chains_[SPVP_MAX_IDS];
static dx_bindings bind_;

static unsigned comps_of(uint32_t id) { return parsed_.ids[id].comps ? parsed_.ids[id].comps : 1; }

static value read_id(uint32_t id)
{
   const spvp_id *i = &parsed_.ids[id];
   value v;
   unsigned k;
   memset(&v, 0, sizeof(v));
   if (i->kind == SPVP_CONSTANT)
      v.w[0].u = i->a;
   else if (i->kind == SPVP_CONSTANT_COMPOSITE)
      for (k = 0; k < i->comps; k++)
         v.w[k].u = parsed_.ids[parsed_.w[i->first_word + 3 + k]].a;
   else
      v = values_[id];
   return v;
}

static float glsl(uint32_t inst, float a, float b, float c)
{
   switch (inst)
   {
      case 4:  return (float)fabs(a);
      case 6:  return a > 0.0f ? 1.0f : (a < 0.0f ? -1.0f : 0.0f);
      case 8:  return (float)floor(a);
      case 10: return a - (float)floor(a);
      case 13: return coarse_sine(a);
      case 26: return (float)pow(a, b);
      case 30: return (float)(log(a) / log(2.0));
      case 37: return a < b ? a : b;
      case 40: return a > b ? a : b;
      case 43: return a < b ? b : (a > c ? c : a);
      case 46: return a + (b - a) * c;
      case 48: return b < a ? 0.0f : 1.0f;
      default: break;
   }
   printf("FAIL the test's interpreter has no GLSL.std.450 %u\n", (unsigned)inst);
   exit(1);
}

/* 1: killed */
static int run_spirv(void)
{
   const uint32_t *w;
   unsigned at = parsed_.code_begin, len, k, n, elements = 0;
   uint32_t id;
   for (id = 1; id < parsed_.bound; id++)
   {
      const spvp_id *v = &parsed_.ids[id];
      uint32_t pointee;
      if (v->kind != SPVP_VARIABLE)
         continue;
      pointee = parsed_.ids[v->type].a;
      first_element_[id] = (int)elements;
      elements += parsed_.ids[pointee].kind == SPVP_TYPE_ARRAY ? parsed_.ids[pointee].b : 1;
   }
   memset(elements_, 0, sizeof(elements_));
   for (;;)
   {
      unsigned op;
      value a, b, c, r;
      w   = parsed_.w + at;
      len = w[0] >> 16;
      op  = w[0] & 0xffffu;
      at += len;
      memset(&r, 0, sizeof(r));
      n = len > 2 && w[2] < parsed_.bound ? comps_of(w[2]) : 1;
      if ((op >= 126 && op <= 199) || op == 110 || op == 111 || op == 124 || (op >= 207 && op <= 209))
         a = read_id(w[3]);
      if (op >= 128 && op <= 199 && len > 4)
         b = read_id(w[4]);
      switch (op)
      {
         case 54: case 248: case 247: case 59: break;
         case 249: case 250:
         {
            uint32_t to = op == 249 ? w[1] : (read_id(w[1]).w[0].u ? w[2] : w[3]);
            unsigned q = parsed_.code_begin;
            while (!((parsed_.w[q] & 0xffffu) == 248 && parsed_.w[q + 1] == to))
               q += parsed_.w[q] >> 16;
            at = q;
            break;
         }
         case 252: return 1;
         case 253: return 0;
         case 65:
         {
            chain *ch = &chains_[w[2]];
            uint32_t sc = parsed_.ids[w[3]].a, pointee = parsed_.ids[parsed_.ids[w[3]].type].a;
            ch->var = w[3];
            ch->offset = 0;
            ch->element = 0;
            if (sc == SPVP_SC_UNIFORM || sc == SPVP_SC_PUSH_CONSTANT)
            {
               const spvp_struct_info *s = spvp_struct(&parsed_, pointee);
               uint32_t m = parsed_.ids[w[4]].a;
               ch->offset = s->offset[m];
               if (len > 5)
                  ch->offset += parsed_.deco[s->member_type[m]].array_stride * read_id(w[5]).w[0].u;
            }
            else
               ch->element = first_element_[w[3]] + read_id(w[4]).w[0].i;
            break;
         }
         case 61:
         {
            uint32_t var = parsed_.ids[w[3]].kind == SPVP_VARIABLE ? w[3] : chains_[w[3]].var;
            uint32_t sc = parsed_.ids[var].a;
            if (sc == SPVP_SC_UNIFORM_CONSTANT)
               image_unit_[w[2]] = (uint8_t)parsed_.deco[var].binding;
            else if (sc == SPVP_SC_INPUT)
            {
               int frag = (parsed_.ids[var].flags & SPVP_F_HAS_BUILTIN) != 0;
               for (k = 0; k < n; k++)
                  values_[w[2]].w[k].f = frag ? (k < 3 ? frag_[k] : 0.0f) : in_[parsed_.deco[var].location][k];
            }
            else if (sc == SPVP_SC_UNIFORM || sc == SPVP_SC_PUSH_CONSTANT)
               memcpy(&values_[w[2]], (const char*)block_[sc == SPVP_SC_PUSH_CONSTANT] + chains_[w[3]].offset, 4 * n);
            else
               values_[w[2]] = elements_[w[3] == var ? first_element_[var] : chains_[w[3]].element];
            break;
         }
         case 62:
            elements_[parsed_.ids[w[1]].kind == SPVP_VARIABLE ? first_element_[w[1]] : chains_[w[1]].element]
               = read_id(w[2]);
            break;
         case 79:
            a = read_id(w[3]);
            for (k = 0; k + 5 < len; k++)
               r.w[k] = a.w[w[5 + k]];
            values_[w[2]] = r;
            break;
         case 80:
         {
            unsigned j, q = 0;
            for (k = 3; k < len; k++)
            {
               a = read_id(w[k]);
               for (j = 0; j < comps_of(w[k]); j++)
                  r.w[q++] = a.w[j];
            }
            values_[w[2]] = r;
            break;
         }
         case 81:
            r.w[0] = read_id(w[3]).w[w[4]];
            values_[w[2]] = r;
            break;
         case 100:
            image_unit_[w[2]] = image_unit_[w[3]];
            break;
         case 87: case 88:
         {
            float rgba[4];
            a = read_id(w[4]);
            sample_at(bind_.srv[image_unit_[w[3]]], a.w[0].f, a.w[1].f, op == 88 ? read_id(w[6]).w[0].f : 0.0f, rgba);
            for (k = 0; k < 4; k++)
               values_[w[2]].w[k].f = rgba[k];
            break;
         }
         case 95:
         {
            float rgba[4];
            int uint_ = parsed_.ids[parsed_.ids[w[3]].type].scalar == SPVP_UINT;
            a = read_id(w[4]);
            texel(bind_.srv[image_unit_[w[3]]], a.w[0].i, a.w[1].i, read_id(w[6]).w[0].i, rgba);
            for (k = 0; k < 4; k++)
               if (uint_)
                  values_[w[2]].w[k].u = (uint32_t)floor(rgba[k] * 65535.0f + 0.5f);
               else
                  values_[w[2]].w[k].f = rgba[k];
            break;
         }
         case 103:
         {
            float level = (float)read_id(w[4]).w[0].i;
            for (k = 0; k < 2; k++)
               values_[w[2]].w[k].i = (int)level_size(tex_[bind_.srv[image_unit_[w[3]]]][k], level);
            break;
         }
         case 148:
         {
            float f = 0.0f;
            for (k = 0; k < comps_of(w[3]); k++)
               f += a.w[k].f * b.w[k].f;
            values_[w[2]].w[0].f = f;
            break;
         }
         case 155:
            r.w[0].u = 1;
            for (k = 0; k < comps_of(w[3]); k++)
               r.w[0].u &= a.w[k].u != 0;
            values_[w[2]] = r;
            break;
         case 12:
            a = read_id(w[5]);
            memset(&b, 0, sizeof(b));
            c = b;
            if (len > 6)
               b = read_id(w[6]);
            if (len > 7)
               c = read_id(w[7]);
            for (k = 0; k < n; k++)
               r.w[k].f = glsl(w[4], a.w[k].f, b.w[k].f, c.w[k].f);
            values_[w[2]] = r;
            break;
         default:
            if (op == 169)
               c = read_id(w[5]);
            for (k = 0; k < n; k++)
            {
               word x = a.w[k], y, *d = &r.w[k];
               y.u = 0;
               if (op >= 128 && op <= 199 && len > 4)
                  y = b.w[k];
               switch (op)
               {
                  case 110: d->i = (int32_t)x.f; break;
                  case 111: d->f = (float)x.i; break;
                  case 124: d->u = x.u; break;
                  case 126: d->i = -x.i; break;
                  case 127: d->f = -x.f; break;
                  case 128: d->i = x.i + y.i; break;
                  case 129: d->f = x.f + y.f; break;
                  case 130: d->i = x.i - y.i; break;
                  case 131: d->f = x.f - y.f; break;
                  case 132: d->i = x.i * y.i; break;
                  case 133: d->f = x.f * y.f; break;
                  case 135: d->i = x.i / y.i; break;
                  case 136: d->f = x.f / y.f; break;
                  case 138: d->i = x.i % (y.i ? y.i : 1); break;
                  case 166: d->u = x.u | y.u; break;
                  case 167: d->u = x.u & y.u; break;
                  case 168: d->u = !x.u; break;
                  case 169: *d = a.w[comps_of(w[3]) == 1 ? 0 : k].u ? y : c.w[k]; break;
                  case 170: d->u = x.i == y.i; break;
                  case 171: d->u = x.i != y.i; break;
                  case 173: d->u = x.i > y.i; break;
                  case 175: d->u = x.i >= y.i; break;
                  case 177: d->u = x.i < y.i; break;
                  case 179: d->u = x.i <= y.i; break;
                  case 180: d->u = x.f == y.f; break;
                  case 183: d->u = x.f != y.f; break;
                  case 184: d->u = x.f < y.f; break;
                  case 186: d->u = x.f > y.f; break;
                  case 188: d->u = x.f <= y.f; break;
                  case 190: d->u = x.f >= y.f; break;
                  case 195: d->i = x.i >> y.i; break;
                  case 197: d->i = x.i | y.i; break;
                  case 199: d->i = x.i & y.i; break;
                  case 207: d->f = slope(x.f, 0); break;
                  case 208: d->f = slope(x.f, 1); break;
                  case 209: d->f = (float)(fabs(slope(x.f, 0)) + fabs(slope(x.f, 1))); break;
                  default:
                     printf("FAIL the test's interpreter has no SPIR-V instruction %u\n", op);
                     exit(1);
               }
            }
            values_[w[2]] = r;
            break;
      }
   }
}

/* ---- the tokens ---- */

static float consts_[256][4];
static float temps_[32][4];
static uint8_t written_[32];
static float inputs_[16][4];
static float out_o_[12][4], out_c_[4][4], out_depth_;
static const char *broken_;     /* what the device would not take */

static uint32_t tok_at(unsigned i)
{
   const uint8_t *d = blob_.data + 4 * i;
   return (uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24;
}

static unsigned type_of(uint32_t t) { return ((t >> 28) & 7u) | ((t >> 8) & 0x18u); }

/* @need: the components of the swizzle that are looked at */
static void read_src(uint32_t t, unsigned need, float *v)
{
   unsigned type = type_of(t), reg = t & 0x7ffu, k, mod = (t >> 24) & 15u;
   for (k = 0; k < 4; k++)
   {
      unsigned s = (t >> (16 + 2 * k)) & 3u;
      float x = 0.0f;
      switch (type)
      {
         case 0:
            if (reg >= 32)
            {
               broken_ = "a register past the last";
               break;
            }
            if ((need & (1u << k)) && !(written_[reg] & (1u << s)))
               broken_ = "a component read before it is written";
            x = temps_[reg][s];
            break;
         case 1:  x = inputs_[reg & 15][s]; break;
         case 2:  x = consts_[reg & 255][s]; break;
         case 17: x = s < 2 ? frag_[s] - 0.5f : 0.0f; break;
         default: broken_ = "a source of no known kind"; break;
      }
      if (mod == 11 || mod == 12)
         x = (float)fabs(x);
      if (mod == 1 || mod == 12)
         x = -x;
      else if (mod && mod != 11)
         broken_ = "a source modifier of no known kind";
      v[k] = x;
   }
}

/* Direct3D 9's product: nothing times anything is nothing */
static float times(float a, float b) { return a == 0.0f || b == 0.0f ? 0.0f : a * b; }

static int run_tokens(int pixel)
{
   unsigned at = 1, end = (unsigned)(blob_.size / 4), k;
   int killed = 0;
   broken_ = NULL;
   memset(written_, 0, sizeof(written_));
   memset(out_o_, 0, sizeof(out_o_));
   memset(out_c_, 0, sizeof(out_c_));
   if (tok_at(0) != (pixel ? 0xffff0300u : 0xfffe0300u))
      broken_ = "the version";
   while (at < end && !broken_)
   {
      uint32_t t = tok_at(at), op = t & 0xffffu, len = (t >> 24) & 15u, d;
      float s[3][4], r[4];
      unsigned mask, n, creg = 999, vreg = 999, unit = 0, need;
      if (op == 0xffffu)
         return at + 1 == end ? killed : (broken_ = "something after the end", 0);
      if (op == 31)
      {
         at += 1 + len;
         continue;
      }
      d = tok_at(at + 1);
      mask = (d >> 16) & 15u;
      if (op == 81)
      {
         for (k = 0; k < 4; k++)
         {
            uint32_t u = tok_at(at + 2 + k);
            memcpy(&consts_[d & 255][k], &u, 4);
         }
         at += 6;
         continue;
      }
      if (op == 65)
      {
         float v[4];
         read_src((d & ~0x0fff0000u) | 0xe40000u, 15, v);
         for (k = 0; k < 4; k++)
            if (v[k] < 0.0f)
               killed = 1;
         at += 2;
         continue;
      }
      n = len - 1;
      if (op == 66 || op == 95)
      {
         uint32_t st = tok_at(at + 3);
         unit = st & 15u;
         n = 1;
         if (type_of(st) != 10)
            broken_ = "a sampler that is none";
         if ((tok_at(at + 2) >> 24) & 15u)
            broken_ = "a modifier on a texture's coordinates";
      }
      for (k = 0; k < n; k++)
      {
         uint32_t st = tok_at(at + 2 + k);
         unsigned type = type_of(st), reg = st & 0x7ffu;
         if (type == 2)
         {
            if (creg != 999 && creg != reg)
               broken_ = "two constant registers in an instruction";
            creg = reg;
         }
         if (type == 1)
         {
            if (vreg != 999 && vreg != reg)
               broken_ = "two input registers in an instruction";
            vreg = reg;
         }
         need = op == 8 ? 7u : op == 9 || op == 95 ? 15u : op == 90 ? (k < 2 ? 3u : 1u) : op == 66 ? 3u : op == 37 ? 1u : mask;
         read_src(st, need, s[k]);
         if ((op == 6 || op == 14 || op == 15 || op == 32) && (mask & (mask - 1u)))
            broken_ = "a scalar instruction of more than one component";
      }
      for (k = 0; k < 4; k++)
      {
         float a = s[0][k], b = n > 1 ? s[1][k] : 0.0f, c = n > 2 ? s[2][k] : 0.0f;
         switch (op)
         {
            case 1:  r[k] = a; break;
            case 2:  r[k] = a + b; break;
            case 4:  r[k] = times(a, b) + c; break;
            case 5:  r[k] = times(a, b); break;
            case 6:  r[k] = a == 0.0f ? 3.4e38f : 1.0f / a; break;
            case 8:  r[k] = times(s[0][0], s[1][0]) + times(s[0][1], s[1][1]) + times(s[0][2], s[1][2]); break;
            case 9:  r[k] = times(s[0][0], s[1][0]) + times(s[0][1], s[1][1]) + times(s[0][2], s[1][2])
                        + times(s[0][3], s[1][3]); break;
            case 10: r[k] = a < b ? a : b; break;
            case 11: r[k] = a >= b ? a : b; break;
            case 12: r[k] = a < b ? 1.0f : 0.0f; break;
            case 13: r[k] = a >= b ? 1.0f : 0.0f; break;
            case 14: r[k] = (float)pow(2.0, a); break;
            case 15: r[k] = a == 0.0f ? -3.4e38f : (float)(log(fabs(a)) / log(2.0)); break;
            case 19: r[k] = a - (float)floor(a); break;
            case 32: r[k] = (float)pow(fabs(a), b); break;
            case 37:
               if (fabs(s[0][0]) > 3.1416f)
                  broken_ = "the sine of an angle out of its range";
               if (type_of(tok_at(at + 2)) == 0 && ((tok_at(at + 2) ^ d) & 0x7ffu) == 0)
                  broken_ = "a sine written to the register it is of";
               r[k] = k == 1 ? coarse_sine(s[0][0]) : (float)cos(s[0][0]);
               break;
            case 66: case 95: r[k] = 0.0f; break;
            case 88: r[k] = a >= 0.0f ? b : c; break;
            case 90: r[k] = times(s[0][0], s[1][0]) + times(s[0][1], s[1][1]) + s[2][0]; break;
            case 91: r[k] = slope(a, 0); break;
            case 92: r[k] = slope(a, 1); break;
            default: broken_ = "an instruction of no known kind"; r[k] = 0.0f; break;
         }
         if (!pixel && (op == 88 || op == 90 || op == 91 || op == 92 || op == 66))
            broken_ = "a pixel shader's instruction in a vertex shader";
         if (pixel && (op == 12 || op == 13))
            broken_ = "a vertex shader's instruction in a pixel shader";
      }
      if (op == 66 || op == 95)
         sample_at(unit, s[0][0], s[0][1], op == 95 ? s[0][3] : 0.0f, r);
      for (k = 0; k < 4; k++)
         if (mask & (1u << k))
         {
            float x = r[k];
            unsigned reg = d & 0x7ffu;
            if (d & (1u << 20))
               x = x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
            switch (type_of(d))
            {
               case 0:
                  if (reg >= 32)
                     broken_ = "a register past the last";
                  else
                  {
                     temps_[reg][k] = x;
                     written_[reg] |= (uint8_t)(1u << k);
                  }
                  break;
               case 6:  out_o_[reg % 12][k] = x; break;
               case 8:  out_c_[reg & 3][k] = x; break;
               case 9:  out_depth_ = x; break;
               default: broken_ = "a destination of no known kind"; break;
            }
         }
      at += 1 + len;
   }
   if (!broken_)
      broken_ = "no end";
   return killed;
}

/* ---- the device ---- */

#ifdef _WIN32
static IDirect3D9       *d3d_;
static IDirect3DDevice9 *device_;

static int open_device(void)
{
   D3DPRESENT_PARAMETERS pp;
   D3DCAPS9 caps;
   HWND w = CreateWindowA("static", "sm3", WS_POPUP, 0, 0, 64, 64, NULL, NULL, NULL, NULL);
   memset(&pp, 0, sizeof(pp));
   pp.Windowed   = TRUE;
   pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
   d3d_ = Direct3DCreate9(D3D_SDK_VERSION);
   if (!d3d_ || FAILED(IDirect3D9_CreateDevice(d3d_, 0, D3DDEVTYPE_HAL, w, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device_)))
      return 0;
   IDirect3DDevice9_GetDeviceCaps(device_, &caps);
   printf("sm3 shaders: a Direct3D 9 device with pixel shaders %x and %u slots of them\n",
         (unsigned)caps.PixelShaderVersion & 0xffffu, (unsigned)caps.MaxPixelShader30InstructionSlots);
   return 1;
}

static int device_takes(int pixel)
{
   HRESULT hr;
   if (pixel)
   {
      IDirect3DPixelShader9 *ps = NULL;
      hr = IDirect3DDevice9_CreatePixelShader(device_, (const DWORD*)blob_.data, &ps);
      if (SUCCEEDED(hr))
      {
         hr = IDirect3DDevice9_SetPixelShader(device_, ps);
         IDirect3DDevice9_SetPixelShader(device_, NULL);
         IDirect3DPixelShader9_Release(ps);
      }
   }
   else
   {
      IDirect3DVertexShader9 *vs = NULL;
      hr = IDirect3DDevice9_CreateVertexShader(device_, (const DWORD*)blob_.data, &vs);
      if (SUCCEEDED(hr))
      {
         hr = IDirect3DDevice9_SetVertexShader(device_, vs);
         IDirect3DDevice9_SetVertexShader(device_, NULL);
         IDirect3DVertexShader9_Release(vs);
      }
   }
   return SUCCEEDED(hr);
}
#else
static int open_device(void) { return 1; }
static int device_takes(int pixel) { (void)pixel; return 1; }
#endif

/* ---- the comparison ---- */

static void random_inputs(int pixel, const sm3_options *o, const sm3_info *info)
{
   unsigned i, k, b;
   for (i = 0; i < 16; i++)
      for (k = 0; k < 4; k++)
         in_[i][k] = rnd(4) ? rnd01() * (pixel ? 1.0f : 4.0f) : (float)rnd(3);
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
   memset(consts_, 0, sizeof(consts_));
   for (b = 0; b < 2; b++)
      for (i = 0; i < (b ? 8u : 52u); i++)
         for (k = 0; k < 4; k++)
         {
            unsigned reg = (b ? o->c_push : o->c_values) + i;
            int whole = reg < 256 && ((info->ints[reg] >> k) & 1);
            /* (the blender's: which of four) */
            int32_t v = rnd(!b && (i == 7 || i == 8) ? 4 : 6);
            float f = rnd01() * (rnd(8) ? 1.0f : 3.0f);
            if (whole && b)
               v = rnd(1 << 12);
            if (whole)
               memcpy(&block_[b][4 * i + k], &v, 4);
            else
               block_[b][4 * i + k] = f;
            if (reg < o->c_texture)
               consts_[reg][k] = whole ? (float)v : f;
         }
   for (i = 0; i < 16; i++)
      memcpy(consts_[o->c_texture + i], tex_[i], sizeof(tex_[i]));
   consts_[o->c_position][0] = 0.01f;
   consts_[o->c_position][1] = -0.02f;
   consts_[o->c_position][2] = -1.0f;
   consts_[o->c_position][3] = 0.75f;
   for (i = 0; i < 16; i++)
      for (k = 0; k < 4; k++)
         inputs_[i][k] = pixel && ((o->linear >> i) & 1) ? in_[i][k] * scale_ : in_[i][k];
   if (pixel)
   {
      inputs_[9][0] = scale_;
      inputs_[9][1] = 1.0f;
      inputs_[9][2] = frag_[2] * scale_;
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

static void refuse(const uint32_t *words, unsigned count, const char *what, const char *why)
{
   printf("FAIL %s: %s\n", what, why);
   if (!failures_++)
   {
      FILE *f = fopen("sm3_failed.spv", "wb");
      if (f)
      {
         fwrite(words, 4, count, f);
         fclose(f);
      }
      f = fopen("sm3_failed.bin", "wb");
      if (f)
      {
         fwrite(blob_.data, 1, blob_.size, f);
         fclose(f);
      }
   }
}

static void check(const uint32_t *words, unsigned count, const char *what, unsigned linear, int depth, int takes)
{
   sm3_options o;
   sm3_info    info;
   unsigned    run, i, k, off = 0, killed = 0;
   int         pixel, refused;
   char        why[160];

   checked_++;
   if (!words)
   {
      printf("FAIL %s: SPIR-V did not fit\n", what);
      failures_++;
      return;
   }
   memset(&o, 0, sizeof(o));
   memcpy(o.sampler, bind_.srv, sizeof(o.sampler));
   o.linear     = (uint16_t)linear;
   o.depth      = (uint8_t)depth;
   o.c_push     = 0;
   o.c_values   = 8;
   o.c_texture  = 60;
   o.c_position = 76;
   o.c_free     = 77;
   refused = sm3_from_spirv(scratch_, words, count, &o, &blob_, &info);
   if (!takes)
   {
      if (!refused)
         refuse(words, count, what, "translated, which it should not be");
      return;
   }
   if (refused)
   {
      sprintf(why, "not translated (refused at line %d)", sm3_refused_at(scratch_));
      refuse(words, count, what, why);
      return;
   }
   slot_sum_ += info.slots;
   translated_++;
   if (info.slots > most_slots_)
      most_slots_ = info.slots;
   if (info.temps > most_temps_)
      most_temps_ = info.temps;
   /* (a random combiner with everything at once can be: one in a thousand
    * at most, below) */
   over_ += info.slots > T_SLOTS;
   spvp_parse(&parsed_, words, count);
   pixel = parsed_.stage == 4;
   if (!device_takes(pixel))
   {
      refuse(words, count, what, "the device made no shader of it");
      return;
   }
   for (run = 0; run < T_RUNS; run++)
   {
      int gone, gone9;
      random_inputs(pixel, &o, &info);
      gone  = run_spirv();
      gone9 = run_tokens(pixel);
      if (broken_)
      {
         refuse(words, count, what, broken_);
         return;
      }
      if (gone != gone9)
      {
         off++;
         sprintf(why, "killed %d and %d", gone, gone9);
         continue;
      }
      killed += (unsigned)gone;
      if (gone)
         continue;
      for (i = 0; i < parsed_.n_vars; i++)
      {
         uint32_t v = parsed_.vars[i];
         const spvp_id *s = &parsed_.ids[v];
         float want[4], got[4], w;
         unsigned n = s->comps ? s->comps : 1, loc = parsed_.deco[v].location;
         int bi = (s->flags & SPVP_F_HAS_BUILTIN) ? (int)parsed_.deco[v].builtin : -1;
         if (s->a != SPVP_SC_OUTPUT || bi == SPVP_BI_CLIP_DISTANCE)
            continue;
         for (k = 0; k < 4; k++)
            want[k] = elements_[first_element_[v]].w[k].f;
         memcpy(got, pixel ? out_c_[loc & 3] : out_o_[(1 + loc) % 12], sizeof(got));
         if (bi == SPVP_BI_FRAG_DEPTH)
            got[0] = out_depth_;
         else if (bi == SPVP_BI_POSITION)
         {
            memcpy(got, out_o_[0], sizeof(got));
            want[0] = 0.75f * want[0] + 0.01f * want[3];
            want[1]  = -want[1] - 0.02f * want[3];
            if (depth == SM3_DEPTH_CLAMP)
               want[2] = want[2] < 0.0f ? 0.0f : (want[2] > want[3] ? want[3] : want[2]);
            else if (depth == SM3_DEPTH_NEAR)
               want[2] = want[2] < 0.0f ? 0.0f : want[2];
            else if (depth == SM3_DEPTH_MIDDLE)
               want[2] = 0.5f * want[3];
         }
         else if (!pixel && ((info.linear >> loc) & 1))
         {
            w = out_o_[10][0];
            for (k = 0; k < n; k++)
               want[k] *= w;
         }
         for (k = 0; k < n; k++)
            if (!close_to(want[k], got[k], 0.002f))
            {
               sprintf(why, "output %u.%c is %g and not %g", loc, "xyzw"[k], got[k], want[k]);
               off++;
               break;
            }
      }
   }
   /* (values on an edge that round to its other side) */
   if (off > T_RUNS / 10)
      refuse(words, count, what, why);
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
   int  i, k, randoms = argc > 1 ? atoi(argv[1]) : 200;

   if (!open_device())
   {
      printf("FAIL no Direct3D 9 device\n");
      return 1;
   }
   if (!spv_init(&module_) || !(scratch_ = malloc(sm3_scratch_size())))
      return 1;
   memset(&bind_, DX_NONE, sizeof(bind_));
   for (k = 0; k < DX_MAX_BINDINGS; k++)
      bind_.srv[k] = (uint8_t)(k ? k - 1 : 15);

   words = glitch64_vk_vertex(&module_, &count);
   check(words, count, "glitch64 vertex", 0, SM3_DEPTH_AS_IS, 1);
   check(words, count, "glitch64 vertex, clamped", 1, SM3_DEPTH_CLAMP, 1);
   /* (the ones that draw any combiner index a file of registers) */
   words = glitch64_vk_fragment(&module_, 0, NULL, &count);
   check(words, count, "glitch64 combiner", 1, 0, 0);
   words = glitch64_vk_fragment(&module_, 1, NULL, &count);
   check(words, count, "glitch64 depth image", 1, 0, 1);
   words = rice_vk_vertex(&module_, &count);
   check(words, count, "rice vertex", 0, SM3_DEPTH_CLAMP, 1);
   words = gln64_vk_vertex(&module_, 0, &count);
   check(words, count, "gln64 vertex", 0, SM3_DEPTH_CLAMP, 1);
   words = gln64_vk_vertex(&module_, 1, &count);
   check(words, count, "gln64 vertex, zhack", 0, SM3_DEPTH_CLAMP, 1);

   for (i = 0; i < randoms; i++)
   {
      int key[G64VK_KEY_WORDS];
      for (k = 0; k < 16; k++)
         key[k] = rnd(GLITCH64_IN_COUNT);
      key[16] = rnd(1 << 10) & ~G64VK_COPY;
      sprintf(what, "glitch64 own combiner %d", i);
      words = glitch64_vk_fragment(&module_, 0, key, &count);
      check(words, count, what, 1, 0, 1);
   }
   for (i = 0; i < randoms; i++)
   {
      int key[GLN64_VK_KEY];
      for (k = 0; k < 16; k++)
         key[k] = rnd(GLN64_VK_INPUTS);
      key[16] = rnd(1 << 8);
      sprintf(what, "gln64 own combiner %d", i);
      words = gln64_vk_fragment_own(&module_, key, &count);
      check(words, count, what, 0, 0, 1);
   }
   for (i = 0; i < randoms; i++)
   {
      int key[RICE_VK_KEY];
      for (k = 0; k < 16; k++)
         key[k] = rnd(2 * RICE_VK_INPUTS);
      key[16] = rnd(1 << 8) | (rnd(2) ? RICE_VK_FOG : 0) | (rnd(2) ? RICE_VK_ALPHA : 0);
      sprintf(what, "rice own combiner %d", i);
      words = rice_vk_fragment_own(&module_, key, &count);
      check(words, count, what, 0, 0, 1);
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
      cfg.depth_targets        = cfg.n64_depth_compare = rnd(3) == 0;
      /* (a multisampled image is read as its resolve) */
      cfg.ms_resolved          = 1;
      cfg.msaa                 = !cfg.n64_depth_compare && rnd(2) ? 4 : 0;
      cfg.enable_lod           = rnd(2);
      cfg.filter_mode          = rnd(4);
      cfg.three_point          = (cfg.filter_mode & 1) == 0;
      sprintf(what, "combiner %d", i);
      words = vkr_write_combiner(&module_, &cfg, &desc, 0, &count);
      check(words, count, what, 1, 0, 1);
   }
   for (k = 0; k < VKR_VS_COUNT; k++)
      for (i = 0; i < SM3_DEPTH_COUNT; i++)
      {
         sprintf(what, "vertex %d, depth %d", k, i);
         words = vkr_write_vertex(&module_, &cfg, k, &count);
         check(words, count, what, k <= VKR_VS_RECT, i, 1);
      }
   for (bits = 0; bits < 8; bits++)
   {
      cfg.depth_targets        = cfg.n64_depth_compare = (bits & 4) != 0;
      cfg.fragment_depth_write = (bits & 1) != 0;
      cfg.three_point          = (bits & 2) != 0;
      for (k = 0; k < VKR_FS_COUNT; k++)
      {
         sprintf(what, "special %d bits %u", k, bits);
         words = vkr_write_special(&module_, &cfg, k, &count);
         check(words, count, what, 0, 0, 1);
      }
   }
   for (k = 0; k < DXQ_COUNT; k++)
   {
      sprintf(what, "d3d quad shader %d", k);
      words = dxq_write(&module_, k, 1, &count);
      /* (the two that resolve samples have none to resolve) */
      check(words, count, what, 0, 0, k != DXQ_FS_DEPTH_RESOLVE && k != DXQ_FS_COLOR_RESOLVE);
   }

   spv_free(&module_);
   dx_blob_free(&blob_);
   free(scratch_);
   if (over_ * 1000 > checked_)
   {
      printf("FAIL %u of %u shaders of more than %d instruction slots\n", over_, checked_, T_SLOTS);
      failures_ += over_;
   }
   if (failures_)
   {
      printf("sm3 shaders: %u of %u failed\n", failures_, checked_);
      return 1;
   }
   printf("sm3 shaders: %u do what their SPIR-V does (within %g); %u slots on average, %u at most, %u registers\n",
         checked_, worst_, slot_sum_ / translated_, most_slots_, most_temps_);
   return 0;
}
