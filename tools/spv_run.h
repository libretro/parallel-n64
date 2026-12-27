#ifndef SPV_RUN_H
#define SPV_RUN_H

/* An interpreter of the renderers' SPIR-V (vk_spirv.c's), for the tests of
 * what translates it: the translated shader must give what this gives, for
 * the same inputs, uniforms and textures. Included once by each test, with
 * SPV_RUN_UNIT(binding), a texture's number, defined before. C89. */

static spvp_module parsed_;

/* ---- what both are given ---- */

static float in_[16][4];        /* vertex attributes, or the pixel's inputs */
static float block_[2][1024];   /* the values, the push block: as they lie */
static float frag_[3];
static int   front_;            /* the facing */
static float scale_;            /* the pixel's w */
static float tex_[16][4];       /* w, h, 1/w, 1/h */
static float stored_[16][6];    /* what a storage image was given: x, y, rgba */
static int   stores_[16];

/* (its own numbers: the same shaders and values wherever it is run, and
 * all 16 bits of them where the C library's have 15) */
static uint32_t rnd_state_ = 1;
static uint32_t rnd_next(void)
{
   rnd_state_ ^= rnd_state_ << 13;
   rnd_state_ ^= rnd_state_ >> 17;
   rnd_state_ ^= rnd_state_ << 5;
   return rnd_state_;
}
static float rnd01(void) { return (float)(rnd_next() >> 16) / 65535.0f; }
static int rnd(int n) { return (int)((rnd_next() >> 4) % (uint32_t)n); }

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

/* textures read as their sampler reads them, the texel there and no other */
static unsigned nearest_;

/* smooth across a texel: a coordinate a rounding away reads the same */
static void sample_at(unsigned unit, float u, float v, float level, float *rgba)
{
   float w = level_size(tex_[unit][0], level), h = level_size(tex_[unit][1], level);
   float x = u * w - 0.5f, y = v * h - 0.5f, fx, fy, t[4][4];
   int   ix = (int)floor(x), iy = (int)floor(y), k;
   if ((nearest_ >> unit) & 1)
   {
      texel(unit, (int)floor(u * w), (int)floor(v * h), (int)level, rgba);
      return;
   }
   fx = x - (float)ix;
   fy = y - (float)iy;
   for (k = 0; k < 4; k++)
      texel(unit, ix + (k & 1), iy + (k >> 1), (int)level, t[k]);
   for (k = 0; k < 4; k++)
      rgba[k] = (t[0][k] * (1.0f - fx) + t[1][k] * fx) * (1.0f - fy) + (t[2][k] * (1.0f - fx) + t[3][k] * fx) * fy;
}

/* What a sampler makes of a draw's steps, for a shader that is to do
 * without them (SPV_LESS_SLOPES): tile 0's texels to a pixel as a power of
 * two. Tile 1's are half as many, and the two that are only looked up for
 * it have the level's number (vkr_level). */
static float level_;
static int   by_level_;
static void sample_by_level(unsigned unit, unsigned binding, float u, float v, float bias, float *rgba)
{
   float at = binding == VKR_BIND_TEX1 ? level_ - 1.0f + bias : 0.0f, most = 7.0f;
   unsigned k;
   if (by_level_ && (binding == VKR_BIND_LEVEL || binding == VKR_BIND_LEVEL_WHOLE))
   {
      at   = level_ + 2.0f + bias;
      most = (float)(VKR_LEVEL_COUNT - 1);
      if (binding == VKR_BIND_LEVEL_WHOLE)
         at = (float)floor(at + 0.5f);
      at = at < 0.0f ? 0.0f : (at > most ? most : at);
      for (k = 0; k < 4; k++)
         rgba[k] = at * (float)VKR_LEVEL_STEP / 255.0f;
      return;
   }
   if (!by_level_)
      at = 0.0f;
   at = (float)floor(at + 0.5f);
   sample_at(unit, u, v, at < 0.0f ? 0.0f : (at > most ? most : at), rgba);
}

/* a derivative: something of the value alone */
static float steep_ = 1.0f;
static float slope(float x, int y) { return x * steep_ * (y ? 0.0625f : 0.03125f); }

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
   memset(stores_, 0, sizeof(stores_));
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
               if (frag && parsed_.deco[var].builtin == SPVP_BI_FRONT_FACING)
                  values_[w[2]].w[0].u = (uint32_t)front_;
               else for (k = 0; k < n; k++)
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
            if (op == 88)
               sample_at(SPV_RUN_UNIT(image_unit_[w[3]]), a.w[0].f, a.w[1].f, read_id(w[6]).w[0].f, rgba);
            else
               sample_by_level(SPV_RUN_UNIT(image_unit_[w[3]]), image_unit_[w[3]], a.w[0].f, a.w[1].f,
                     len > 6 ? read_id(w[6]).w[0].f : 0.0f, rgba);
            for (k = 0; k < 4; k++)
               values_[w[2]].w[k].f = rgba[k];
            break;
         }
         case 95:
         {
            float rgba[4];
            int uint_ = parsed_.ids[parsed_.ids[w[3]].type].scalar == SPVP_UINT;
            a = read_id(w[4]);
            texel(SPV_RUN_UNIT(image_unit_[w[3]]), a.w[0].i, a.w[1].i, read_id(w[6]).w[0].i, rgba);
            for (k = 0; k < 4; k++)
               if (uint_)
                  values_[w[2]].w[k].u = (uint32_t)floor(rgba[k] * 65535.0f + 0.5f);
               else
                  values_[w[2]].w[k].f = rgba[k];
            break;
         }
         case 98: /* (a storage image: a float a texel) */
         {
            float rgba[4];
            a = read_id(w[4]);
            texel(SPV_RUN_UNIT(image_unit_[w[3]]), a.w[0].i, a.w[1].i, 0, rgba);
            r.w[0].f = rgba[0];
            r.w[3].f = 1.0f;
            values_[w[2]] = r;
            break;
         }
         case 99:
         {
            unsigned u = SPV_RUN_UNIT(image_unit_[w[1]]);
            a = read_id(w[2]);
            b = read_id(w[3]);
            stored_[u][0] = (float)a.w[0].i;
            stored_[u][1] = (float)a.w[1].i;
            for (k = 0; k < 4; k++)
               stored_[u][2 + k] = b.w[k].f;
            stores_[u]++;
            break;
         }
         case 103:
         {
            float level = (float)read_id(w[4]).w[0].i;
            for (k = 0; k < 2; k++)
               values_[w[2]].w[k].i = (int)level_size(tex_[SPV_RUN_UNIT(image_unit_[w[3]])][k], level);
            break;
         }
         case 104: /* (a multisampled image has one level) */
            for (k = 0; k < 2; k++)
               values_[w[2]].w[k].i = (int)tex_[SPV_RUN_UNIT(image_unit_[w[3]])][k];
            break;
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

#endif
