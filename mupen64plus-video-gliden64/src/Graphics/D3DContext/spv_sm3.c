/* vk_spirv.c's SPIR-V as Direct3D 9 shader model 3 tokens. C89.
 *
 * Shader model 3 has 32 registers, reads one constant register and one
 * input register an instruction, and takes derivatives (a sample that
 * picks its own level among them) only where no branch depends on a
 * value. So nothing here branches: both sides of a selection are worked
 * out and what they stored is chosen between where they meet. A kill is
 * done by the condition that leads to it. A variable is then no register
 * but the value it last had, every value is written once, what nothing
 * reads is dropped, and registers are given out by the component.
 *
 * An integer is a float with a whole value: exact to 2^24, which nothing
 * the renderer's shaders count reaches. A condition is a float that is
 * true at zero and above, or (inv) below it: what the cmp instruction
 * tests, so most comparisons are one subtraction or none.
 *
 * Refused: what needs a register file that is indexed (the shaders that
 * draw any combiner), storage images, multisampled textures.
 *
 * Shader model 2 (sm3_options.two) comes out of the same, with less to
 * spend: "shader model 2" below has what is done for it. */

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "dx_shader.h"
#include "spv_parse.h"

#define SM3_MAX_INS    8192
#define SM3_MAX_VREGS  8192
#define SM3_MAX_SLOTS  256     /* variables, an array's elements one each */
#define SM3_MAX_DEPTH  24
#define SM3_TEMPS      32
#define SM3_MAX_CHOICE 8      /* the most an index nothing is known of picks from */
#define SM3_LOOK_BACK 128
#define SM3_AUX        9       /* the location of (w, clip distance, z) */
#define SM2_AUX        7       /* shader model 2's, of (x, y, z, w): the pixel's place and depth, times w */
#define SM2_CONSTS     32      /* a pixel shader's */
#define SM2_FAR        1.0e30f /* a bound that is none */

/* opcodes */
enum
{
   S_MOV = 1, S_ADD = 2, S_MAD = 4, S_MUL = 5, S_RCP = 6, S_DP3 = 8, S_DP4 = 9,
   S_MIN = 10, S_MAX = 11, S_SLT = 12, S_SGE = 13, S_EXP = 14, S_LOG = 15, S_FRC = 19,
   S_DCL = 31, S_POW = 32, S_ABS = 35, S_SINCOS = 37, S_KILL = 65, S_TEX = 66, S_DEF = 81, S_CMP = 88,
   S_DP2ADD = 90, S_DSX = 91, S_DSY = 92, S_TEXLDD = 93, S_TEXLDL = 95,
   S_TEXLDB = 0xfe /* (S_TEX and a flag) */, S_DEAD = 0xff
};

/* register types */
enum
{
   T_TEMP = 0, T_INPUT = 1, T_CONST = 2, T_TEXTURE = 3, T_RASTOUT = 4, T_OUTPUT = 6, T_COLOROUT = 8,
   T_DEPTHOUT = 9, T_SAMPLER = 10, T_MISC = 17
};

/* where a value is */
enum { K_NONE = 0, K_VREG, K_INPUT, K_CONST, K_IMM, K_POS };

typedef struct sm3_src
{
   uint8_t  kind;
   uint8_t  n;
   uint8_t  neg, abs;     /* -|x| with both */
   uint8_t  inv;          /* a condition: true below zero */
   uint8_t  swz[4];
   uint8_t  pad;
   uint16_t reg;
   float    imm[4];       /* K_IMM: a lane each, no swizzle, no modifier */
} sm3_src;

typedef struct sm3_ins
{
   uint8_t  op;
   uint8_t  n_src;
   uint8_t  sat;
   uint8_t  lanes;        /* the lanes written */
   uint8_t  out;          /* 0: a vreg; else 1 + the register type */
   uint8_t  sampler;
   uint16_t dst;
   sm3_src  s[3];
} sm3_ins;

typedef struct sm3_vreg
{
   uint32_t first, last;  /* instructions */
   uint32_t def;          /* the last to write it */
   uint8_t  n;
   uint8_t  fixed;        /* lane k is component k */
   uint8_t  live;         /* the lanes something reads */
   uint8_t  reg;
   uint8_t  map[4];
   uint8_t  given;
} sm3_vreg;

typedef struct sm3_level
{
   sm3_src  cond;
   uint32_t else_label, merge_label;
   uint8_t  in_else;
   uint8_t  dead[2];      /* a side that ended in a kill */
   uint8_t  outer_dead;
   sm3_src  before[SM3_MAX_SLOTS];
   sm3_src  then_[SM3_MAX_SLOTS];
} sm3_level;

typedef struct sm3_ptr
{
   uint32_t var;
   uint32_t idx[2];
   uint8_t  count;
} sm3_ptr;

/* Two megabytes, of which a shader uses a few hundredths: zeroed is what
 * is above @p, and by what the module has of them the arrays by id. The
 * rest is written before it is read. */
typedef struct sm3_ctx
{
   sm3_src      now[SM3_MAX_SLOTS];
   unsigned     n_slots;
   unsigned     n_levels;
   int          dead;
   unsigned     n_ins;
   unsigned     n_vregs;
   uint8_t      pool_n[256];
   unsigned     n_pool;
   sm3_src      in_linear[16];
   sm3_src      in_scale;                 /* w, as the pixel has it */
   sm3_src      frag_coord;
   uint8_t      in_comps[16];
   uint8_t      in_read[16];
   int          pos_read;
   const sm3_options *o;
   const sm3_two *two;                    /* NULL: shader model 3 */
   int          tidy;                     /* the swizzles are few */
   sm3_src      doomed[4];                /* shader model 2: below zero where the pixel is killed */
   unsigned     n_doomed;
   sm3_info    *info;
   dx_blob     *out;
   int          pixel;
   int          failed;
   int          refused_at;
   spvp_module  p;
   sm3_src      val[SPVP_MAX_IDS];
   uint8_t      image[SPVP_MAX_IDS];      /* 1 + the binding */
   uint8_t      bits[SPVP_MAX_IDS];       /* an integer known to have no more; 0: not known */
   sm3_ptr      ptr[SPVP_MAX_IDS];
   uint16_t     slot[SPVP_MAX_IDS];       /* 1 + a variable's first */
   sm3_level    level[SM3_MAX_DEPTH];
   sm3_ins      ins[SM3_MAX_INS];
   uint32_t     key[SM3_MAX_INS];         /* ins_key of each, as it was put: what op3 looks through */
   sm3_vreg     vreg[SM3_MAX_VREGS];
   float        pool[256][4];
   /* shader model 2: what each value lies between, and what is worked out
    * before the draw (its values are the constants from SM3_HOST on) */
   float        lo[SM3_MAX_VREGS], hi[SM3_MAX_VREGS];
   float        host_lo[SM3_HOST_OPS], host_hi[SM3_HOST_OPS];
   sm3_host     host;
} sm3_ctx;

size_t sm3_scratch_size(void) { return sizeof(sm3_ctx); }

int sm3_refused_at(const void *scratch)
{
   const sm3_ctx *c = (const sm3_ctx*)scratch;
   return c->refused_at ? c->refused_at : -c->p.refused_at;
}

#define SM3_FAIL(c) do { (c)->failed = 1; if (!(c)->refused_at) (c)->refused_at = __LINE__; } while (0)
#define SM3_REFUSE do { SM3_FAIL(c); return -1; } while (0)

static unsigned lanes_of(unsigned n) { return (1u << n) - 1u; }

/* ---- values ---- */

static sm3_src immediate(float a, unsigned n)
{
   sm3_src v;
   unsigned k;
   memset(&v, 0, sizeof(v));
   v.kind = K_IMM;
   v.n    = (uint8_t)n;
   for (k = 0; k < 4; k++)
   {
      v.imm[k] = a;
      v.swz[k] = (uint8_t)k;
   }
   return v;
}

static sm3_src in_register(unsigned kind, unsigned reg, unsigned n)
{
   sm3_src v;
   unsigned k;
   memset(&v, 0, sizeof(v));
   v.kind = (uint8_t)kind;
   v.n    = (uint8_t)n;
   v.reg  = (uint16_t)reg;
   for (k = 0; k < 4; k++)
      v.swz[k] = (uint8_t)k;
   return v;
}

/* lane @a of @v in lane 0, and so on */
static sm3_src pick(const sm3_src *v, unsigned n, unsigned a, unsigned b, unsigned d, unsigned e)
{
   sm3_src r = *v;
   unsigned at[4], k;
   at[0] = a; at[1] = b; at[2] = d; at[3] = e;
   r.n = (uint8_t)n;
   for (k = 0; k < 4; k++)
   {
      unsigned from = at[k < n ? k : n - 1] & 3u;
      r.swz[k] = v->swz[from];
      r.imm[k] = v->imm[from];
   }
   return r;
}

static sm3_src lane(const sm3_src *v, unsigned k) { return pick(v, 1, k, k, k, k); }

static sm3_src spread(const sm3_src *v, unsigned n)
{
   if (v->n == 1 && n > 1)
      return pick(v, n, 0, 0, 0, 0);
   return *v;
}

static sm3_src negated(sm3_src v)
{
   unsigned k;
   if (v.kind == K_IMM)
      for (k = 0; k < 4; k++)
         v.imm[k] = -v.imm[k];
   else
      v.neg ^= 1;
   return v;
}

static sm3_src absolute(sm3_src v)
{
   unsigned k;
   if (v.kind == K_IMM)
      for (k = 0; k < 4; k++)
         v.imm[k] = v.imm[k] < 0.0f ? -v.imm[k] : v.imm[k];
   else
   {
      v.neg = 0;
      v.abs = 1;
   }
   return v;
}

static int all_are(const sm3_src *v, float x)
{
   unsigned k;
   if (v->kind != K_IMM)
      return 0;
   for (k = 0; k < v->n; k++)
      if (v->imm[k] != x)
         return 0;
   return 1;
}

static int same(const sm3_src *a, const sm3_src *b)
{
   unsigned k;
   if (a->kind != b->kind || a->inv != b->inv || a->n != b->n)
      return 0;
   for (k = 0; k < a->n; k++)
      if (a->kind == K_IMM ? a->imm[k] != b->imm[k] : a->swz[k] != b->swz[k])
         return 0;
   return a->kind == K_IMM || (a->reg == b->reg && a->neg == b->neg && a->abs == b->abs);
}

/* ---- instructions ---- */

static uint32_t ins_key(unsigned op, unsigned lanes, unsigned n_src)
{
   return op | lanes << 8 | n_src << 16;
}

static sm3_ins *put(sm3_ctx *c, unsigned op, unsigned dst, unsigned lanes, unsigned n_src)
{
   sm3_ins *i;
   if (c->n_ins >= SM3_MAX_INS)
   {
      SM3_FAIL(c);
      c->n_ins = 0;
   }
   i = &c->ins[c->n_ins];
   memset(i, 0, sizeof(*i));
   i->op    = (uint8_t)op;
   i->dst   = (uint16_t)dst;
   i->lanes = (uint8_t)lanes;
   i->n_src = (uint8_t)n_src;
   c->key[c->n_ins] = ins_key(op, lanes, n_src);
   c->vreg[dst].def = c->n_ins++;
   return i;
}

static unsigned new_vreg(sm3_ctx *c, unsigned n)
{
   sm3_vreg *v;
   if (c->n_vregs >= SM3_MAX_VREGS)
   {
      SM3_FAIL(c);
      c->n_vregs = 1;
   }
   v = &c->vreg[c->n_vregs];
   memset(v, 0, sizeof(*v));
   v->n = (uint8_t)n;
   if (c->two)
   {
      c->lo[c->n_vregs] = -SM2_FAR;
      c->hi[c->n_vregs] = SM2_FAR;
   }
   return c->n_vregs++;
}

/* the lanes of its operand @k instruction @op of @n lanes reads */
static unsigned operand_lanes(unsigned op, unsigned n, unsigned k)
{
   switch (op)
   {
      case S_DP3:    return 3;
      case S_DP4:    return 4;
      case S_DP2ADD: return k < 2 ? 2 : 1;
      default:       return n;
   }
}

static int is_linear(const sm3_ctx *c, unsigned location);
static sm3_src choose(sm3_ctx *c, unsigned n, sm3_src cond, sm3_src a, sm3_src b);
static sm3_src mul(sm3_ctx *c, unsigned n, sm3_src a, sm3_src b);

/* ---- shader model 2: what is worked out at once, before the draw, or
 * not at all ---- */

/* Shader model 2's pixel shaders have 64 instructions, so nothing is left
 * to them that is known without the pixel. What reads immediates alone is
 * an immediate; what reads uniforms besides goes into a small program the
 * renderer runs when it sets the constants (sm3_host_run), its results
 * constants too. And each value has bounds: textures and the uniforms that
 * are colours lie between 0 and 1, and a comparison they decide, or a
 * clamp to where a value is anyway, is no instruction. */

static float sm2_times(float a, float b) { return a == 0.0f || b == 0.0f ? 0.0f : a * b; }

static int sm2_unwritable(float f) { return !(f >= -3.0e38f && f <= 3.0e38f); }

/* one lane of @op; 0 where it is none that is done here */
static int sm2_eval(unsigned op, float a, float b, float e, float *r)
{
   switch (op)
   {
      case S_MOV: *r = a; return 1;
      case S_ADD: *r = a + b; return 1;
      case S_MUL: *r = sm2_times(a, b); return 1;
      case S_MAD: *r = sm2_times(a, b) + e; return 1;
      case S_MIN: *r = a < b ? a : b; return 1;
      case S_MAX: *r = a >= b ? a : b; return 1;
      case S_FRC: *r = a - (float)floor(a); return 1;
      case S_ABS: *r = (float)fabs(a); return 1;
      case S_CMP: *r = a >= 0.0f ? b : e; return 1;
      case S_RCP: *r = a == 0.0f ? 3.4e38f : 1.0f / a; return 1;
      case S_EXP: *r = (float)pow(2.0, a); return 1;
      case S_LOG: *r = a == 0.0f ? -3.4e38f : (float)(log(fabs(a)) / log(2.0)); return 1;
      case S_POW: *r = (float)pow(fabs(a), b); return 1;
      default: break;
   }
   return 0;
}

static int sm2_unit(const sm3_ctx *c, const sm3_src *v)
{
   unsigned k;
   if (v->reg >= SM3_HOST || !c->two->unit)
      return 0;
   for (k = 0; k < v->n; k++)
      if (!((c->two->unit[v->reg] >> v->swz[k]) & 1))
         return 0;
   return 1;
}

static void sm2_range(const sm3_ctx *c, const sm3_src *v, float *lo, float *hi)
{
   float a = -SM2_FAR, b = SM2_FAR, t;
   unsigned k;
   switch (v->kind)
   {
      case K_IMM:
         a = b = v->imm[0];
         for (k = 1; k < v->n; k++)
         {
            a = v->imm[k] < a ? v->imm[k] : a;
            b = v->imm[k] > b ? v->imm[k] : b;
         }
         *lo = a;
         *hi = b;
         return;
      case K_VREG:
         a = c->lo[v->reg];
         b = c->hi[v->reg];
         break;
      case K_CONST:
         if (v->reg >= SM3_HOST)
         {
            a = c->host_lo[v->reg - SM3_HOST];
            b = c->host_hi[v->reg - SM3_HOST];
         }
         else if (sm2_unit(c, v))
         {
            a = 0.0f;
            b = 1.0f;
         }
         break;
      case K_INPUT:
         if (c->pixel && ((c->two->unit_in >> v->reg) & 1) && !is_linear(c, v->reg))
         {
            a = 0.0f;
            b = 1.0f;
         }
         break;
      default:
         break;
   }
   if (v->abs)
   {
      t = a < 0.0f ? -a : a;
      if (a <= 0.0f && b >= 0.0f)
         a = 0.0f;
      else
         a = t < (b < 0.0f ? -b : b) ? t : (b < 0.0f ? -b : b);
      b = b < 0.0f ? -b : b;
      b = t > b ? t : b;
   }
   if (v->neg)
   {
      t = a;
      a = -b;
      b = -t;
   }
   *lo = a;
   *hi = b;
}

static void sm2_product_range(const float *a, const float *b, float *r)
{
   unsigned k;
   if (a[0] <= -SM2_FAR || a[1] >= SM2_FAR || b[0] <= -SM2_FAR || b[1] >= SM2_FAR)
   {
      r[0] = -SM2_FAR;
      r[1] = SM2_FAR;
      return;
   }
   r[0] = r[1] = a[0] * b[0];
   for (k = 1; k < 4; k++)
   {
      const float p = a[k & 1] * b[k >> 1];
      r[0] = p < r[0] ? p : r[0];
      r[1] = p > r[1] ? p : r[1];
   }
}

/* what the result of @op on @s lies between */
static void sm2_result_range(const sm3_ctx *c, unsigned op, const sm3_src *s, float *lo, float *hi)
{
   float a[2], b[2], e[2], r[2];
   r[0] = -SM2_FAR;
   r[1] = SM2_FAR;
   a[0] = b[0] = e[0] = -SM2_FAR;
   a[1] = b[1] = e[1] = SM2_FAR;
   if (s[0].kind)
      sm2_range(c, &s[0], &a[0], &a[1]);
   if (s[1].kind)
      sm2_range(c, &s[1], &b[0], &b[1]);
   if (s[2].kind)
      sm2_range(c, &s[2], &e[0], &e[1]);
   switch (op)
   {
      case S_MOV:
         r[0] = a[0];
         r[1] = a[1];
         break;
      case S_ABS:
         r[0] = a[0] >= 0.0f ? a[0] : 0.0f;
         r[1] = -a[0] > a[1] ? -a[0] : a[1];
         break;
      case S_ADD:
         r[0] = a[0] + b[0];
         r[1] = a[1] + b[1];
         break;
      case S_MUL:
         sm2_product_range(a, b, r);
         break;
      case S_MAD:
         sm2_product_range(a, b, r);
         r[0] += e[0];
         r[1] += e[1];
         break;
      case S_MIN:
         r[0] = a[0] < b[0] ? a[0] : b[0];
         r[1] = a[1] < b[1] ? a[1] : b[1];
         break;
      case S_MAX:
         r[0] = a[0] > b[0] ? a[0] : b[0];
         r[1] = a[1] > b[1] ? a[1] : b[1];
         break;
      case S_FRC: case S_SGE: case S_SLT:
         r[0] = 0.0f;
         r[1] = 1.0f;
         break;
      case S_CMP:
         r[0] = b[0] < e[0] ? b[0] : e[0];
         r[1] = b[1] > e[1] ? b[1] : e[1];
         break;
      case S_EXP: case S_POW:
         r[0] = 0.0f;
         break;
      default:
         break;
   }
   *lo = r[0] <= -SM2_FAR ? -SM2_FAR : r[0];
   *hi = r[1] >= SM2_FAR ? SM2_FAR : r[1];
}

static void sm2_bound(sm3_ctx *c, unsigned d, unsigned op, const sm3_src *s)
{
   sm2_result_range(c, op, s, &c->lo[d], &c->hi[d]);
}

static void sm2_bound_all(sm3_ctx *c, unsigned d, unsigned n, const sm3_src *each)
{
   unsigned k;
   c->lo[d] = SM2_FAR;
   c->hi[d] = -SM2_FAR;
   for (k = 0; k < n; k++)
   {
      float lo, hi;
      sm2_range(c, &each[k], &lo, &hi);
      c->lo[d] = lo < c->lo[d] ? lo : c->lo[d];
      c->hi[d] = hi > c->hi[d] ? hi : c->hi[d];
   }
}

static int sm2_is_ahead(const sm3_src *v) { return v->kind == K_IMM || v->kind == K_CONST; }

/* a constant the renderer works out: lane k by @op of @s's lanes k */
static sm3_src sm2_host(sm3_ctx *c, unsigned op, unsigned n, const sm3_src *s, unsigned count)
{
   sm3_host_op *h;
   sm3_src v;
   unsigned i, k, j;
   sm3_host_op want;
   memset(&v, 0, sizeof(v));
   memset(&want, 0, sizeof(want));
   want.op    = (uint8_t)op;
   want.lanes = (uint8_t)n;
   for (k = 0; k < 4; k++)
      want.reg[k] = SM3_HOST_IMM;
   for (k = 0; k < count; k++)
      for (j = 0; j < 4; j++)
      {
         const unsigned l = j < n ? j : n - 1;
         if (s[k].kind == K_IMM)
         {
            want.reg[k]    = SM3_HOST_IMM;
            want.imm[k][j] = s[k].imm[l];
         }
         else
         {
            want.reg[k]    = s[k].reg;
            want.swz[k][j] = s[k].swz[l];
            want.mod[k]    = (uint8_t)(s[k].neg | s[k].abs << 1);
         }
      }
   for (i = 0; i < c->host.count && memcmp(&c->host.op[i], &want, sizeof(want)); i++)
      ;
   if (i == SM3_HOST_OPS)
      return v;
   if (i == c->host.count)
   {
      h  = &c->host.op[c->host.count++];
      *h = want;
      sm2_result_range(c, op, s, &c->host_lo[i], &c->host_hi[i]);
   }
   return in_register(K_CONST, SM3_HOST + i, n);
}

/* @op of @n lanes, where no pixel is asked: an immediate or a constant */
static sm3_src sm2_ahead(sm3_ctx *c, unsigned op, unsigned n, const sm3_src *s, unsigned count)
{
   sm3_src  r;
   float    alo, ahi, blo, bhi, dummy;
   unsigned k, j, imms = 1, before = 1;
   memset(&r, 0, sizeof(r));
   for (k = 0; k < count; k++)
   {
      imms   &= s[k].kind == K_IMM;
      before &= (unsigned)sm2_is_ahead(&s[k]);
   }
   if (op != S_MOV && before && c->pixel && sm2_eval(op, 1.0f, 1.0f, 1.0f, &dummy))
   {
      if (!imms)
         return sm2_host(c, op, n, s, count);
      r = immediate(0.0f, n);
      for (j = 0; j < 4; j++)
      {
         const unsigned l = j < n ? j : n - 1;
         sm2_eval(op, s[0].imm[l], count > 1 ? s[1].imm[l] : 0.0f, count > 2 ? s[2].imm[l] : 0.0f, &r.imm[j]);
         if (sm2_unwritable(r.imm[j]))
         {
            memset(&r, 0, sizeof(r));
            return r;
         }
      }
      return r;
   }
   if (op == S_MIN || op == S_MAX)
   {
      sm2_range(c, &s[0], &alo, &ahi);
      sm2_range(c, &s[1], &blo, &bhi);
      if (alo >= bhi)
         return op == S_MAX ? s[0] : s[1];
      if (blo >= ahi)
         return op == S_MAX ? s[1] : s[0];
   }
   if (op == S_ADD && s[0].kind == K_VREG && s[1].kind == K_IMM && !s[0].abs)
   {
      /* a choice of two immediates and one more: the choice of the sums */
      const sm3_ins *i = &c->ins[c->vreg[s[0].reg].def];
      if (i->op == S_CMP && !i->sat && i->lanes == lanes_of(c->vreg[s[0].reg].n) && i->s[1].kind == K_IMM
          && i->s[2].kind == K_IMM)
      {
         sm3_src x = pick(&i->s[0], n, s[0].swz[0], s[0].swz[1], s[0].swz[2], s[0].swz[3]);
         sm3_src y = pick(&i->s[1], n, s[0].swz[0], s[0].swz[1], s[0].swz[2], s[0].swz[3]);
         sm3_src z = pick(&i->s[2], n, s[0].swz[0], s[0].swz[1], s[0].swz[2], s[0].swz[3]);
         for (j = 0; j < 4; j++)
         {
            y.imm[j] = (s[0].neg ? -y.imm[j] : y.imm[j]) + s[1].imm[j];
            z.imm[j] = (s[0].neg ? -z.imm[j] : z.imm[j]) + s[1].imm[j];
         }
         return choose(c, n, x, y, z);
      }
   }
   return r;
}

/* a product that is no multiplication */
static sm3_src sm2_product(sm3_ctx *c, unsigned n, sm3_src a, sm3_src b)
{
   const sm3_ins *i;
   sm3_src r;
   unsigned j;
   memset(&r, 0, sizeof(r));
   if (all_are(&a, 0.0f) || all_are(&b, 0.0f))
      return immediate(0.0f, n);
   if (all_are(&a, -1.0f))
      return negated(b);
   if (all_are(&b, -1.0f))
      return negated(a);
   if (a.kind == K_IMM)
   {
      r = a;
      a = b;
      b = r;
      memset(&r, 0, sizeof(r));
   }
   if (a.kind != K_VREG || a.abs)
      return r;
   i = &c->ins[c->vreg[a.reg].def];
   if (i->sat || i->lanes != lanes_of(c->vreg[a.reg].n))
      return r;
   if (i->op == S_CMP && i->s[1].kind == K_IMM && i->s[2].kind == K_IMM)
   {
      /* of a choice between nothing and a number */
      sm3_src x = pick(&i->s[0], n, a.swz[0], a.swz[1], a.swz[2], a.swz[3]);
      sm3_src y = pick(&i->s[1], n, a.swz[0], a.swz[1], a.swz[2], a.swz[3]);
      sm3_src z = pick(&i->s[2], n, a.swz[0], a.swz[1], a.swz[2], a.swz[3]);
      if (b.kind == K_IMM)
      {
         for (j = 0; j < 4; j++)
         {
            y.imm[j] = sm2_times(a.neg ? -y.imm[j] : y.imm[j], b.imm[j]);
            z.imm[j] = sm2_times(a.neg ? -z.imm[j] : z.imm[j], b.imm[j]);
         }
         return choose(c, n, x, y, z);
      }
      if (all_are(&y, 0.0f) && (all_are(&z, 1.0f) || all_are(&z, -1.0f)))
         return choose(c, n, x, y, (z.imm[0] < 0.0f) != (a.neg != 0) ? negated(b) : b);
      if (all_are(&z, 0.0f) && (all_are(&y, 1.0f) || all_are(&y, -1.0f)))
         return choose(c, n, x, (y.imm[0] < 0.0f) != (a.neg != 0) ? negated(b) : b, z);
      return r;
   }
   if (i->op == S_MUL && sm2_is_ahead(&b))
   {
      /* two factors of which no pixel is asked: one */
      const unsigned k = sm2_is_ahead(&i->s[1]) ? 1 : 0;
      if (sm2_is_ahead(&i->s[k]))
      {
         sm3_src x = pick(&i->s[k ^ 1], n, a.swz[0], a.swz[1], a.swz[2], a.swz[3]);
         sm3_src y = pick(&i->s[k], n, a.swz[0], a.swz[1], a.swz[2], a.swz[3]);
         return mul(c, n, a.neg ? negated(x) : x, mul(c, n, y, b));
      }
   }
   return r;
}

/* lanes that no pixel is asked for, from wherever they are */
static sm3_src sm2_gathered(sm3_ctx *c, unsigned n, const sm3_src *each, int anyway)
{
   sm3_src  r;
   unsigned k, consts = 0, one = 1;
   memset(&r, 0, sizeof(r));
   for (k = 0; k < n; k++)
   {
      if (!sm2_is_ahead(&each[k]))
         return r;
      consts += each[k].kind == K_CONST;
      one    &= each[k].kind == each[0].kind && each[k].reg == each[0].reg && each[k].neg == each[0].neg
         && each[k].abs == each[0].abs;
   }
   if (!consts || (one && !anyway) || !c->pixel || c->host.count + 1 > SM3_HOST_OPS)
      return r;
   {
      /* a lane at a time of what may be four registers' */
      sm3_host_op *h = &c->host.op[c->host.count];
      memset(h, 0, sizeof(*h));
      h->op    = SM3_HOST_GATHER;
      h->lanes = (uint8_t)n;
      for (k = 0; k < 4; k++)
      {
         const sm3_src *v = &each[k < n ? k : n - 1];
         h->reg[k]    = v->kind == K_IMM ? SM3_HOST_IMM : v->reg;
         h->swz[0][k] = v->kind == K_IMM ? 0 : v->swz[0];
         h->mod[k]    = (uint8_t)(v->kind == K_IMM ? 0 : v->neg | v->abs << 1);
         h->imm[0][k] = v->kind == K_IMM ? v->imm[0] : 0.0f;
      }
      for (k = 0; k < c->host.count && memcmp(&c->host.op[k], h, sizeof(*h)); k++)
         ;
      if (k == c->host.count)
      {
         float lo = SM2_FAR, hi = -SM2_FAR, a, b;
         unsigned j;
         for (j = 0; j < n; j++)
         {
            sm2_range(c, &each[j], &a, &b);
            lo = a < lo ? a : lo;
            hi = b > hi ? b : hi;
         }
         c->host_lo[k] = lo;
         c->host_hi[k] = hi;
         c->host.count++;
      }
   }
   return in_register(K_CONST, SM3_HOST + k, n);
}

/* a condition no pixel is asked for: 1 or 0, else -1 */
static int sm2_known(const sm3_ctx *c, const sm3_src *cond)
{
   float lo, hi;
   if (!c->two)
      return -1;
   sm2_range(c, cond, &lo, &hi);
   if (lo >= 0.0f)
      return !cond->inv;
   if (hi < 0.0f)
      return cond->inv;
   return -1;
}

static float sm3_host_lane(const sm3_host_op *h, unsigned k, unsigned swz, unsigned mod, float imm,
      const float (*uniforms)[4], const float (*done)[4])
{
   float v;
   if (h->reg[k] == SM3_HOST_IMM)
      return imm;
   v = h->reg[k] >= SM3_HOST ? done[h->reg[k] - SM3_HOST][swz] : uniforms[h->reg[k]][swz];
   if (mod & 2)
      v = (float)fabs(v);
   return (mod & 1) ? -v : v;
}

void sm3_host_run(const sm3_host_op *op, unsigned count, const float (*uniforms)[4], float (*out)[4])
{
   unsigned i, k, j;
   for (i = 0; i < count; i++)
   {
      const sm3_host_op *h = &op[i];
      for (j = 0; j < 4; j++)
      {
         float s[3];
         if (h->op == SM3_HOST_GATHER)
         {
            out[i][j] = sm3_host_lane(h, j, h->swz[0][j], h->mod[j], h->imm[0][j], uniforms, (const float (*)[4])out);
            continue;
         }
         for (k = 0; k < 3; k++)
            s[k] = sm3_host_lane(h, k, h->swz[k][j], h->mod[k], h->imm[k][j], uniforms, (const float (*)[4])out);
         sm2_eval(h->op, s[0], s[1], s[2], &out[i][j]);
         /* (a device may take none of the rest) */
         if (sm2_unwritable(out[i][j]))
            out[i][j] = out[i][j] < 0.0f ? -3.0e38f : 3.0e38f;
      }
   }
}

/* ---- both models ---- */

/* Every value is written once and nothing branches: what was worked out
 * once is what it would be again. Looked for among the last. */
static sm3_src op3(sm3_ctx *c, unsigned op, unsigned n, sm3_src a, sm3_src b, sm3_src e)
{
   unsigned count = e.kind ? 3 : b.kind ? 2 : 1, d, k, back;
   sm3_src  s[3];
   const uint32_t key = ins_key(op, lanes_of(n), count);
   sm3_ins *i;
   s[0] = a;
   s[1] = b;
   s[2] = e;
   for (k = 0; k < count; k++)
      s[k].n = (uint8_t)operand_lanes(op, n, k);
   if (c->two)
   {
      a = sm2_ahead(c, op, n, s, count);
      if (a.kind)
         return a;
   }
   for (back = 1; back <= SM3_LOOK_BACK && back <= c->n_ins; back++)
   {
      if (c->key[c->n_ins - back] != key)
         continue;
      i = &c->ins[c->n_ins - back];
      if (i->sat || c->vreg[i->dst].n != n)
         continue;
      for (k = 0; k < count && same(&i->s[k], &s[k]); k++)
         ;
      if (k == count)
         return in_register(K_VREG, i->dst, n);
   }
   d = new_vreg(c, n);
   i = put(c, op, d, lanes_of(n), count);
   for (k = 0; k < count; k++)
      i->s[k] = s[k];
   if (c->two)
      sm2_bound(c, d, op, s);
   return in_register(K_VREG, d, n);
}

static sm3_src op2(sm3_ctx *c, unsigned op, unsigned n, sm3_src a, sm3_src b)
{
   sm3_src none;
   memset(&none, 0, sizeof(none));
   return op3(c, op, n, a, b, none);
}

static sm3_src op1(sm3_ctx *c, unsigned op, unsigned n, sm3_src a)
{
   sm3_src none;
   memset(&none, 0, sizeof(none));
   return op3(c, op, n, a, none, none);
}

/* an instruction that does one component: once a lane */
static sm3_src by_lane(sm3_ctx *c, unsigned op, unsigned n, sm3_src a, const sm3_src *b)
{
   unsigned d, k;
   if (a.n == 1 && (!b || b->n == 1))
      n = 1;
   if (c->two)
   {
      sm3_src s[3], r;
      memset(s, 0, sizeof(s));
      s[0] = spread(&a, n);
      if (b)
         s[1] = spread(b, n);
      r = sm2_ahead(c, op, n, s, b ? 2 : 1);
      if (r.kind)
         return r;
   }
   d = new_vreg(c, n);
   for (k = 0; k < n; k++)
   {
      sm3_ins *i = put(c, op, d, 1u << k, b ? 2 : 1);
      i->s[0] = spread(&a, n);
      if (b)
         i->s[1] = spread(b, n);
      if (c->two)
         sm2_bound(c, d, op, i->s);
   }
   return in_register(K_VREG, d, n);
}

static sm3_src mul(sm3_ctx *c, unsigned n, sm3_src a, sm3_src b)
{
   a = spread(&a, n);
   b = spread(&b, n);
   if (a.kind == K_IMM && b.kind == K_IMM)
   {
      unsigned k;
      for (k = 0; k < 4; k++)
         a.imm[k] *= b.imm[k];
      return a;
   }
   if (all_are(&a, 1.0f))
      return b;
   if (all_are(&b, 1.0f))
      return a;
   if (c->two)
   {
      sm3_src r = sm2_product(c, n, a, b);
      if (r.kind)
         return r;
   }
   return op2(c, S_MUL, n, a, b);
}

/* the product @a is, if an instruction made it whole */
static const sm3_ins *product(const sm3_ctx *c, const sm3_src *a)
{
   const sm3_ins *i;
   if (a->kind != K_VREG || a->abs)
      return NULL;
   i = &c->ins[c->vreg[a->reg].def];
   return i->op == S_MUL && i->lanes == lanes_of(c->vreg[a->reg].n) ? i : NULL;
}

/* a + b, one instruction with a product either of them is */
static sm3_src add(sm3_ctx *c, unsigned n, sm3_src a, sm3_src b)
{
   const sm3_ins *i;
   a = spread(&a, n);
   b = spread(&b, n);
   if (a.kind == K_IMM && b.kind == K_IMM)
   {
      unsigned k;
      for (k = 0; k < 4; k++)
         a.imm[k] += b.imm[k];
      return a;
   }
   if (all_are(&a, 0.0f))
      return b;
   if (all_are(&b, 0.0f))
      return a;
   if (!product(c, &a) && product(c, &b))
   {
      sm3_src t = a;
      a = b;
      b = t;
   }
   if ((i = product(c, &a)) != NULL)
   {
      sm3_src x = pick(&i->s[0], n, a.swz[0], a.swz[1], a.swz[2], a.swz[3]);
      sm3_src y = pick(&i->s[1], n, a.swz[0], a.swz[1], a.swz[2], a.swz[3]);
      return op3(c, S_MAD, n, a.neg ? negated(x) : x, y, b);
   }
   return op2(c, S_ADD, n, a, b);
}

static sm3_src sub(sm3_ctx *c, unsigned n, sm3_src a, sm3_src b) { return add(c, n, a, negated(b)); }

/* @n lanes from @count values */
static sm3_src compose(sm3_ctx *c, unsigned n, const sm3_src *parts, unsigned count)
{
   sm3_src  each[4], r;
   unsigned k, j, at = 0, d;
   uint8_t  done = 0;
   int      one = 1, imms = 1;
   memset(each, 0, sizeof(each));
   for (k = 0; k < count; k++)
      for (j = 0; j < parts[k].n && at < 4; j++)
         each[at++] = lane(&parts[k], j);
   if (at < n)
   {
      SM3_FAIL(c);
      return immediate(0.0f, n);
   }
   for (k = 0; k < n; k++)
   {
      if (each[k].kind != K_IMM)
         imms = 0;
      if (each[k].kind != each[0].kind || each[k].reg != each[0].reg || each[k].neg != each[0].neg
          || each[k].abs != each[0].abs)
         one = 0;
   }
   if (c->two)
   {
      r = sm2_gathered(c, n, each, 0);
      if (r.kind)
         return r;
   }
   if (one || imms)
   {
      /* only another order of what is there */
      r = each[0];
      r.n = (uint8_t)n;
      for (k = 0; k < 4; k++)
      {
         r.swz[k] = each[k < n ? k : n - 1].swz[0];
         r.imm[k] = each[k < n ? k : n - 1].imm[0];
      }
      return r;
   }
   d = new_vreg(c, n);
   for (k = 0; k < n; k++)
   {
      sm3_src s = each[k];
      unsigned mask = 0;
      if (done & (1u << k))
         continue;
      for (j = k; j < n; j++)
         if (each[j].kind == s.kind && each[j].reg == s.reg && each[j].neg == s.neg && each[j].abs == s.abs)
         {
            mask |= 1u << j;
            s.swz[j] = each[j].swz[0];
            s.imm[j] = each[j].imm[0];
         }
      s.n = (uint8_t)n;
      put(c, S_MOV, d, mask, 1)->s[0] = s;
      done |= (uint8_t)mask;
   }
   if (c->two)
      sm2_bound_all(c, d, n, each);
   return in_register(K_VREG, d, n);
}

static sm3_src floor_of(sm3_ctx *c, unsigned n, sm3_src a)
{
   unsigned k;
   if (a.kind == K_IMM)
   {
      for (k = 0; k < 4; k++)
         a.imm[k] = (float)floor(a.imm[k]);
      return a;
   }
   return op2(c, S_ADD, n, a, negated(op1(c, S_FRC, n, a)));
}

/* ---- conditions ---- */

/* @a where @cond holds, @b where not */
static sm3_src choose(sm3_ctx *c, unsigned n, sm3_src cond, sm3_src a, sm3_src b)
{
   sm3_src t, u, r;
   if (cond.inv)
   {
      t = a;
      a = b;
      b = t;
      cond.inv = 0;
   }
   cond = spread(&cond, n);
   a = spread(&a, n);
   b = spread(&b, n);
   if (same(&a, &b))
      return a;
   if (cond.kind == K_IMM && n == 1)
      return cond.imm[0] >= 0.0f ? a : b;
   if (c->two)
   {
      float lo, hi;
      sm2_range(c, &cond, &lo, &hi);
      if (lo >= 0.0f)
         return a;
      if (hi < 0.0f)
         return b;
   }
   if (c->pixel)
      return op3(c, S_CMP, n, cond, a, b);
   /* x >= -x is x >= 0, and reads one register */
   if (all_are(&b, 0.0f) && all_are(&a, 1.0f))
      return op2(c, S_SGE, n, cond, negated(cond));
   if (all_are(&a, 0.0f) && all_are(&b, 1.0f))
      return op2(c, S_SLT, n, cond, negated(cond));
   t = op2(c, S_SGE, n, cond, negated(cond));
   u = op2(c, S_SLT, n, cond, negated(cond));
   r = op2(c, S_MUL, n, u, b);
   return op3(c, S_MAD, n, t, a, r);
}

/* the condition with inv clear */
static sm3_src upright(sm3_ctx *c, sm3_src a)
{
   if (!a.inv)
      return a;
   if (c->pixel)
      return choose(c, a.n, a, immediate(1.0f, a.n), immediate(-1.0f, a.n));
   return op2(c, S_ADD, a.n, choose(c, a.n, a, immediate(1.0f, a.n), immediate(0.0f, a.n)), immediate(-0.5f, a.n));
}

static sm3_src opposite(sm3_src a)
{
   a.inv ^= 1;
   return a;
}

static sm3_src both(sm3_ctx *c, sm3_src a, sm3_src b)
{
   unsigned n = a.n > b.n ? a.n : b.n;
   sm3_src  r;
   if (sm2_known(c, &a) == 1 || sm2_known(c, &b) == 0)
      return spread(&b, n);
   if (sm2_known(c, &b) == 1 || sm2_known(c, &a) == 0)
      return spread(&a, n);
   if (a.inv && b.inv)
   {
      a.inv = b.inv = 0;
      r = op2(c, S_MAX, n, spread(&a, n), spread(&b, n));
      r.inv = 1;
      return r;
   }
   if (a.inv != b.inv && c->pixel)
   {
      sm3_src yes = a.inv ? b : a, no = a.inv ? a : b;
      no.inv = 0;
      return choose(c, n, no, immediate(-1.0f, n), yes);
   }
   a = upright(c, a);
   b = upright(c, b);
   return op2(c, S_MIN, n, spread(&a, n), spread(&b, n));
}

static sm3_src either(sm3_ctx *c, sm3_src a, sm3_src b)
{
   return opposite(both(c, opposite(a), opposite(b)));
}

static sm3_src equal(sm3_ctx *c, unsigned n, sm3_src a, sm3_src b)
{
   sm3_src d;
   if (all_are(&b, 0.0f))
      d = spread(&a, n);
   else if (all_are(&a, 0.0f))
      d = spread(&b, n);
   else
      d = sub(c, n, a, b);
   return negated(absolute(d));
}

/* a >= b */
static sm3_src at_least(sm3_ctx *c, unsigned n, sm3_src a, sm3_src b) { return sub(c, n, a, b); }

/* ---- what an id is ---- */

static sm3_src constant(sm3_ctx *c, uint32_t id)
{
   const spvp_id *i = &c->p.ids[id];
   sm3_src v = immediate(0.0f, 1), one;
   unsigned k;
   if (i->kind == SPVP_CONSTANT)
   {
      float f;
      if (i->scalar == SPVP_FLOAT)
         memcpy(&f, &i->a, 4);
      else if (i->scalar == SPVP_SINT)
         f = (float)(int32_t)i->a;
      else
         f = (float)i->a;
      return immediate(f, 1);
   }
   v.n = i->comps;
   for (k = 0; k < 4; k++)
   {
      uint32_t part = c->p.w[i->first_word + 3 + (k < i->comps ? k : i->comps - 1u)];
      if (part >= c->p.bound || c->p.ids[part].kind != SPVP_CONSTANT)
      {
         SM3_FAIL(c);
         break;
      }
      one = constant(c, part);
      v.imm[k] = one.imm[0];
   }
   return v;
}

static sm3_src get(sm3_ctx *c, uint32_t id)
{
   if (id >= c->p.bound)
   {
      SM3_FAIL(c);
      return immediate(0.0f, 1);
   }
   if (c->p.ids[id].kind == SPVP_CONSTANT || c->p.ids[id].kind == SPVP_CONSTANT_COMPOSITE)
      return constant(c, id);
   if (c->val[id].kind == K_NONE)
   {
      SM3_FAIL(c);
      return immediate(0.0f, 1);
   }
   return c->val[id];
}

static unsigned storage(const sm3_ctx *c, uint32_t var) { return c->p.ids[var].a; }

static int builtin(const sm3_ctx *c, uint32_t var)
{
   return (c->p.ids[var].flags & SPVP_F_HAS_BUILTIN) ? (int)c->p.deco[var].builtin : -1;
}

static int is_linear(const sm3_ctx *c, unsigned location) { return (c->info->linear >> location) & 1; }

/* w, as the pixel has it: one over what the device made of the vertices' */
static sm3_src pixel_scale(sm3_ctx *c)
{
   if (!c->in_scale.kind)
   {
      sm3_src aux = in_register(K_INPUT, c->two ? SM2_AUX : SM3_AUX, 4);
      c->in_scale = op1(c, S_RCP, 1, lane(&aux, c->two ? 3 : 0));
   }
   return c->in_scale;
}

/* a pixel shader's input, once it is what was handed over */
static sm3_src pixel_input(sm3_ctx *c, uint32_t var, unsigned n)
{
   unsigned at = c->p.deco[var].location;
   sm3_src  v;
   if (builtin(c, var) == SPVP_BI_FRAG_COORD)
   {
      /* The pixel's centre, and its depth, which the device does not say:
       * z over w, as the vertex shader hands them over. (Its w: no shader
       * here asks.) */
      if (!c->frag_coord.kind && c->two)
      {
         /* (where the pixel is comes from the vertices as well) */
         sm3_src parts[2], scale = pixel_scale(c);
         parts[0] = op2(c, S_MUL, 3, in_register(K_INPUT, SM2_AUX, 3), spread(&scale, 3));
         parts[1] = immediate(1.0f, 1);
         c->frag_coord = compose(c, 4, parts, 2);
      }
      if (!c->frag_coord.kind)
      {
         sm3_src parts[3];
         parts[0] = op2(c, S_ADD, 2, in_register(K_POS, 0, 2), immediate(0.5f, 2));
         parts[1] = in_register(K_INPUT, SM3_AUX, 3);
         parts[1] = op2(c, S_MUL, 1, lane(&parts[1], 2), pixel_scale(c));
         parts[2] = immediate(1.0f, 1);
         c->frag_coord = compose(c, 4, parts, 3);
      }
      return c->frag_coord;
   }
   if (at >= (c->two ? SM2_AUX : SM3_AUX) || (c->p.ids[var].flags & SPVP_F_FLAT))
   {
      SM3_FAIL(c);
      return immediate(0.0f, n);
   }
   c->in_comps[at] = (uint8_t)n;
   v = in_register(K_INPUT, at, n);
   if (((c->p.ids[var].flags & SPVP_F_NOPERSPECTIVE) != 0) && !is_linear(c, at))
      SM3_FAIL(c);
   if (!is_linear(c, at))
      return v;
   if (!c->in_linear[at].kind)
   {
      sm3_src scale = pixel_scale(c);
      c->in_linear[at] = op2(c, S_MUL, n, v, spread(&scale, n));
      if (c->two && ((c->two->unit_in >> at) & 1))
      {
         c->lo[c->in_linear[at].reg] = 0.0f;
         c->hi[c->in_linear[at].reg] = 1.0f;
      }
   }
   return c->in_linear[at];
}

/* One of a few, by an index of which nothing is known: the differences
 * from the halves between are found four at a time, and each value takes
 * the place of the one before where the index is past its half. */
static sm3_src one_of(sm3_ctx *c, unsigned n, sm3_src index, const sm3_src *of, unsigned count)
{
   sm3_src  r = of[0], past, halves;
   unsigned i, k;
   memset(&past, 0, sizeof(past));
   for (i = 1; i < count; i++)
   {
      unsigned at = (i - 1) & 3u, left = count - i > 4 ? 4 : count - i;
      if (!at)
      {
         halves = immediate(0.0f, left);
         for (k = 0; k < 4; k++)
            halves.imm[k] = 0.5f - (float)(i + (k < left ? k : left - 1));
         past = add(c, left, index, halves);
      }
      r = choose(c, n, lane(&past, at), of[i], r);
   }
   return r;
}

/* a member of a block, whole or one of an array's */
static sm3_src uniform(sm3_ctx *c, const sm3_ptr *pt, unsigned n, int scalar)
{
   const spvp_struct_info *s = spvp_struct(&c->p, spvp_pointee(&c->p, pt->var));
   uint32_t member, offset, stride = 0, length = 0, type;
   unsigned base, k, i;
   sm3_src  ix, each[SM3_MAX_CHOICE];
   if (!s || !pt->count || c->p.ids[pt->idx[0]].kind != SPVP_CONSTANT
       || (member = c->p.ids[pt->idx[0]].a) >= s->count)
   {
      SM3_FAIL(c);
      return immediate(0.0f, n);
   }
   base   = storage(c, pt->var) == SPVP_SC_PUSH_CONSTANT ? c->o->c_push : c->o->c_values;
   offset = s->offset[member];
   type   = s->member_type[member];
   if (c->p.ids[type].kind == SPVP_TYPE_ARRAY)
   {
      stride = c->p.deco[type].array_stride;
      length = c->p.ids[type].b;
   }
   if ((pt->count == 2) != (stride != 0))
   {
      SM3_FAIL(c);
      return immediate(0.0f, n);
   }
   ix = pt->count == 2 ? get(c, pt->idx[1]) : immediate(0.0f, 1);
   if (ix.kind == K_IMM)
   {
      offset += stride * (uint32_t)ix.imm[0];
      length  = 1;
   }
   if ((offset & 3) || (offset & 15) + 4 * n > 16 || base + (offset + stride * length) / 16 >= 224
       || (length > 1 && (stride & 15)))
   {
      SM3_FAIL(c);
      return immediate(0.0f, n);
   }
   if (length > SM3_MAX_CHOICE)
   {
      SM3_FAIL(c);
      return immediate(0.0f, n);
   }
   if (!length)
      length = 1;
   if (c->two && c->two->known && length == 1 && scalar != SPVP_FLOAT)
   {
      /* an integer the shader is for one value of */
      const unsigned reg = base + offset / 16, first = (offset & 15) / 4;
      if (((c->two->known[reg] >> first) & lanes_of(n)) == lanes_of(n))
      {
         ix = immediate(0.0f, n);
         for (k = 0; k < 4; k++)
            ix.imm[k] = c->two->value[reg][first + (k < n ? k : n - 1)];
         c->info->asked[reg] |= (uint8_t)(lanes_of(n) << first);
         return ix;
      }
   }
   for (i = 0; i < length; i++)
   {
      unsigned reg = base + (offset + stride * i) / 16, first = (offset & 15) / 4;
      each[i] = in_register(K_CONST, reg, n);
      for (k = 0; k < 4; k++)
         each[i].swz[k] = (uint8_t)(first + (k < n ? k : n - 1));
      if (scalar != SPVP_FLOAT)
         for (k = 0; k < n; k++)
            c->info->ints[reg] |= (uint8_t)(1u << (first + k));
   }
   return one_of(c, n, ix, each, length);
}

/* the slot a pointer names, or -1 */
static int slot_of(sm3_ctx *c, uint32_t pointer)
{
   const sm3_ptr *pt;
   sm3_src  ix;
   unsigned length;
   if (c->p.ids[pointer].kind == SPVP_VARIABLE)
      return (int)c->slot[pointer] - 1;
   pt = &c->ptr[pointer];
   if (!pt->var || pt->count != 1 || !c->slot[pt->var])
      SM3_REFUSE;
   ix     = get(c, pt->idx[0]);
   length = c->p.ids[spvp_pointee(&c->p, pt->var)].b;
   if (ix.kind != K_IMM || ix.imm[0] < 0.0f || ix.imm[0] >= (float)length)
      SM3_REFUSE;
   return (int)c->slot[pt->var] - 1 + (int)ix.imm[0];
}

static void load(sm3_ctx *c, uint32_t id, uint32_t pointer)
{
   unsigned n = c->p.ids[id].comps;
   uint32_t var = c->p.ids[pointer].kind == SPVP_VARIABLE ? pointer : c->ptr[pointer].var;
   int      at;
   switch (storage(c, var))
   {
      case SPVP_SC_UNIFORM_CONSTANT:
         if (c->p.deco[var].binding >= DX_MAX_BINDINGS || c->o->sampler[c->p.deco[var].binding] == DX_NONE)
            SM3_FAIL(c);
         c->image[id] = (uint8_t)(1 + c->p.deco[var].binding);
         return;
      case SPVP_SC_INPUT:
         if (c->pixel)
            c->val[id] = pixel_input(c, var, n);
         else
         {
            if (c->p.deco[var].location >= 16)
               SM3_FAIL(c);
            c->val[id] = in_register(K_INPUT, c->p.deco[var].location & 15, n);
            if (c->two && ((c->two->bgra >> (c->p.deco[var].location & 15)) & 1))
               c->val[id] = pick(&c->val[id], n, 2, 1, 0, 3);
         }
         return;
      case SPVP_SC_UNIFORM:
      case SPVP_SC_PUSH_CONSTANT:
         if (pointer == var)
            SM3_FAIL(c);
         else
            c->val[id] = uniform(c, &c->ptr[pointer], n, c->p.ids[id].scalar);
         return;
      default:
         break;
   }
   if (pointer != var && c->ptr[pointer].count == 1 && get(c, c->ptr[pointer].idx[0]).kind != K_IMM)
   {
      /* an element of a small array */
      sm3_src  each[SM3_MAX_CHOICE];
      unsigned count = c->p.ids[spvp_pointee(&c->p, var)].b, k;
      if (!count || count > SM3_MAX_CHOICE || !c->slot[var])
      {
         SM3_FAIL(c);
         return;
      }
      for (k = 0; k < count; k++)
         each[k] = c->now[c->slot[var] - 1 + k].kind ? c->now[c->slot[var] - 1 + k] : immediate(0.0f, n);
      c->val[id] = one_of(c, n, get(c, c->ptr[pointer].idx[0]), each, count);
      return;
   }
   if ((at = slot_of(c, pointer)) < 0)
   {
      SM3_FAIL(c);
      return;
   }
   /* (never written on the way here: anything will do) */
   c->val[id] = c->now[at].kind ? c->now[at] : immediate(0.0f, n);
}

/* ---- textures ---- */

static unsigned sampler_of(sm3_ctx *c, uint32_t id)
{
   if (id >= c->p.bound || !c->image[id])
   {
      SM3_FAIL(c);
      return 0;
   }
   return c->o->sampler[c->image[id] - 1];
}

/* a register or an input, as it is: what the texture instructions and the
 * derivatives read */
static sm3_src plain(sm3_ctx *c, sm3_src v)
{
   if ((v.kind == K_VREG || v.kind == K_INPUT) && !v.neg && !v.abs
       && (!c->two || (v.swz[0] == 0 && (v.n < 2 || v.swz[1] == 1))))
      return v;
   return op1(c, S_MOV, v.n, v);
}

static sm3_src sampled(sm3_ctx *c, unsigned op, unsigned s, sm3_src at)
{
   unsigned d = new_vreg(c, 4);
   sm3_ins *i = put(c, op, d, 0xf, 1);
   i->s[0]    = at;
   i->sampler = (uint8_t)s;
   c->vreg[d].fixed = 1;
   if (c->two)
   {
      /* (a texture has nothing else) */
      c->lo[d] = 0.0f;
      c->hi[d] = 1.0f;
   }
   return in_register(K_VREG, d, 4);
}

/* Shader model 2 has no sample of a level said. A texture read by texels
 * has no more than the one (@only); of another it is asked for by the
 * gradients that are that level's, on a device that takes them. */
static sm3_src sm2_sample_level(sm3_ctx *c, unsigned s, sm3_src uv, sm3_src level, int only)
{
   sm3_src size, across, down, each[2], r;
   uv = plain(c, pick(&uv, 2, 0, 1, 1, 1));
   if (only)
      return sampled(c, S_TEX, s, uv);
   if (!c->two->gradients)
   {
      SM3_FAIL(c);
      return immediate(0.0f, 4);
   }
   c->info->sizes |= (uint16_t)(1u << s);
   size    = in_register(K_CONST, c->o->c_texture + s, 4);
   across  = mul(c, 2, pick(&size, 2, 2, 3, 3, 3), by_lane(c, S_EXP, 1, level, NULL));
   each[0] = lane(&across, 0);
   each[1] = immediate(0.0f, 1);
   r       = compose(c, 2, each, 2);
   each[0] = each[1];
   each[1] = lane(&across, 1);
   down    = plain(c, compose(c, 2, each, 2));
   across  = plain(c, r);
   r       = sampled(c, S_TEXLDD, s, uv);
   c->ins[c->n_ins - 1].n_src = 3;
   c->ins[c->n_ins - 1].s[1]  = across;
   c->ins[c->n_ins - 1].s[2]  = down;
   return r;
}

static sm3_src sample_level(sm3_ctx *c, unsigned s, sm3_src uv, sm3_src level, int only)
{
   sm3_src parts[3];
   if (c->two)
      return sm2_sample_level(c, s, uv, level, only);
   parts[0] = pick(&uv, 2, 0, 1, 1, 1);
   parts[1] = immediate(0.0f, 1);
   parts[2] = level;
   return sampled(c, S_TEXLDL, s, plain(c, compose(c, 4, parts, 3)));
}

/* (w, h, 1/w, 1/h) of the texture's level */
static sm3_src size_of(sm3_ctx *c, unsigned s, sm3_src level)
{
   sm3_src size = in_register(K_CONST, c->o->c_texture + s, 4), wh, parts[2];
   c->info->sizes |= (uint16_t)(1u << s);
   if (all_are(&level, 0.0f))
      return size;
   wh = mul(c, 2, pick(&size, 2, 0, 1, 1, 1), by_lane(c, S_EXP, 1, negated(level), NULL));
   wh = op2(c, S_MAX, 2, floor_of(c, 2, wh), immediate(1.0f, 2));
   parts[0] = wh;
   parts[1] = by_lane(c, S_RCP, 2, wh, NULL);
   return compose(c, 4, parts, 2);
}

/* OpImageFetch: the texel's own centre, where a filter gives it alone */
static void fetch(sm3_ctx *c, const uint32_t *w)
{
   unsigned s = sampler_of(c, w[3]);
   uint32_t type = c->p.ids[w[3]].type;
   sm3_src  level, size, uv, r;
   if (c->p.ids[type].b)
   {
      SM3_FAIL(c);
      return;
   }
   level = get(c, w[6]);
   size  = size_of(c, s, level);
   uv    = get(c, w[4]);
   uv    = mul(c, 2, add(c, 2, uv, immediate(0.5f, 2)), pick(&size, 2, 2, 3, 3, 3));
   r     = sample_level(c, s, uv, level, all_are(&level, 0.0f));
   if (c->p.ids[type].scalar == SPVP_UINT)
      /* sixteen bits, read as a part of one */
      r = floor_of(c, 4, add(c, 4, mul(c, 4, r, immediate(65535.0f, 4)), immediate(0.5f, 4)));
   c->val[w[2]] = r;
}

/* ---- the instructions ---- */

static sm3_src truncated(sm3_ctx *c, unsigned n, sm3_src a)
{
   sm3_src m;
   if (a.kind == K_IMM)
   {
      unsigned k;
      for (k = 0; k < 4; k++)
         a.imm[k] = (float)(int)a.imm[k];
      return a;
   }
   m = floor_of(c, n, absolute(a));
   return choose(c, n, a, m, negated(m));
}

static int power_of_two(float f)
{
   uint32_t u = (uint32_t)f;
   return f >= 1.0f && (float)u == f && !(u & (u - 1u));
}

/* a & mask, the mask bits side by side */
static sm3_src masked(sm3_ctx *c, unsigned n, sm3_src a, uint32_t mask)
{
   unsigned low = 0, bits = 0;
   sm3_src  r;
   if (!mask || mask >= (1u << 24))
   {
      SM3_FAIL(c);
      return a;
   }
   while (!((mask >> low) & 1u))
      low++;
   while ((mask >> (low + bits)) & 1u)
      bits++;
   if (mask >> (low + bits))
      SM3_FAIL(c);
   r = op1(c, S_FRC, n, mul(c, n, a, immediate(1.0f / (float)(1u << (low + bits)), n)));
   r = mul(c, n, r, immediate((float)(1u << bits), n));
   if (low)
      r = mul(c, n, floor_of(c, n, r), immediate((float)(1u << low), n));
   return r;
}

/* The lowest three bits of @v as conditions */
static sm3_src three_bits(sm3_ctx *c, sm3_src v)
{
   sm3_src parts = immediate(0.5f, 3);
   parts.imm[1] = 0.25f;
   parts.imm[2] = parts.imm[3] = 0.125f;
   return add(c, 3, op1(c, S_FRC, 3, mul(c, 3, v, parts)), immediate(-0.5f, 3));
}

/* a | b, b of three bits: those of them a has not are added to it */
static sm3_src joined(sm3_ctx *c, unsigned n, sm3_src a, sm3_src b)
{
   sm3_src  each[4], worth = immediate(1.0f, 3);
   unsigned k;
   worth.imm[1] = 2.0f;
   worth.imm[2] = worth.imm[3] = 4.0f;
   for (k = 0; k < n; k++)
   {
      sm3_src has = three_bits(c, lane(&a, k)), new_ = three_bits(c, lane(&b, k));
      new_    = choose(c, 3, has, immediate(0.0f, 3), choose(c, 3, new_, worth, immediate(0.0f, 3)));
      each[k] = add(c, 1, op2(c, S_DP3, 1, new_, immediate(1.0f, 3)), lane(&a, k));
   }
   return compose(c, n, each, n);
}

static void ext_inst(sm3_ctx *c, const uint32_t *w)
{
   unsigned n = c->p.ids[w[2]].comps, k;
   sm3_src  a = get(c, w[5]), b, r;
   a = spread(&a, n);
   memset(&b, 0, sizeof(b));
   if (w[4] == 26 || w[4] == 37 || w[4] == 40 || w[4] == 43 || w[4] == 46 || w[4] == 48)
   {
      b = get(c, w[6]);
      b = spread(&b, n);
   }
   switch (w[4])
   {
      case 4: /* FAbs */
         r = absolute(a);
         break;
      case 6: /* FSign */
         r = choose(c, n, a, immediate(1.0f, n), immediate(-1.0f, n));
         r = choose(c, n, negated(absolute(a)), immediate(0.0f, n), r);
         break;
      case 8: /* Floor */
         r = floor_of(c, n, a);
         break;
      case 10: /* Fract */
         r = op1(c, S_FRC, n, a);
         break;
      case 13: /* Sin: the angle brought between -pi and pi, which is what
                * the instruction takes; it writes the sine to y */
      {
         sm3_src each[4];
         a = op1(c, S_FRC, n, add(c, n, mul(c, n, a, immediate(0.159154943f, n)), immediate(0.5f, n)));
         a = add(c, n, mul(c, n, a, immediate(6.28318531f, n)), immediate(-3.14159265f, n));
         for (k = 0; k < n; k++)
         {
            unsigned d = new_vreg(c, 2);
            c->vreg[d].fixed = 1;
            put(c, S_SINCOS, d, 2, 1)->s[0] = lane(&a, k);
            c->lo[d] = -1.0f;
            c->hi[d] = 1.0f;
            r = in_register(K_VREG, d, 2);
            each[k] = lane(&r, 1);
         }
         r = compose(c, n, each, n);
         break;
      }
      case 26: /* Pow */
         r = by_lane(c, S_POW, n, a, &b);
         break;
      case 30: /* Log2 */
         r = by_lane(c, S_LOG, n, a, NULL);
         break;
      case 37: /* FMin */
         r = op2(c, S_MIN, n, a, b);
         break;
      case 40: /* FMax */
         r = op2(c, S_MAX, n, a, b);
         break;
      case 43: /* FClamp */
      {
         sm3_src hi = get(c, w[7]);
         hi = spread(&hi, n);
         if (c->two && sm2_is_ahead(&a) && sm2_is_ahead(&b) && sm2_is_ahead(&hi))
         {
            r = op2(c, S_MIN, n, op2(c, S_MAX, n, a, b), hi);
            break;
         }
         if (c->two && all_are(&b, 0.0f) && all_are(&hi, 1.0f))
         {
            float from, to;
            sm2_range(c, &a, &from, &to);
            if (from >= 0.0f && to <= 1.0f)
            {
               r = a;
               break;
            }
         }
         if (all_are(&b, 0.0f) && all_are(&hi, 1.0f) && (c->pixel || !c->two))
         {
            unsigned d = new_vreg(c, n);
            put(c, S_MOV, d, lanes_of(n), 1)->s[0] = a;
            c->ins[c->n_ins - 1].sat = 1;
            c->lo[d] = 0.0f;
            c->hi[d] = 1.0f;
            r = in_register(K_VREG, d, n);
         }
         else
            r = op2(c, S_MIN, n, op2(c, S_MAX, n, a, b), hi);
         break;
      }
      case 46: /* FMix: a + (b - a) * t */
      {
         sm3_src t = get(c, w[7]);
         r = add(c, n, mul(c, n, sub(c, n, b, a), t), a);
         break;
      }
      case 48: /* Step(edge, x) */
         r = choose(c, n, at_least(c, n, b, a), immediate(1.0f, n), immediate(0.0f, n));
         break;
      default:
         SM3_FAIL(c);
         return;
   }
   r.n = (uint8_t)n;
   c->val[w[2]] = r;
}

static void divide(sm3_ctx *c, const uint32_t *w, unsigned n, sm3_src a, sm3_src b)
{
   unsigned k;
   if (b.kind == K_IMM)
   {
      for (k = 0; k < 4; k++)
         b.imm[k] = 1.0f / b.imm[k];
      c->val[w[2]] = mul(c, n, a, b);
      return;
   }
   c->val[w[2]] = mul(c, n, a, by_lane(c, S_RCP, n, b, NULL));
   c->val[w[2]].n = (uint8_t)n;
}

static void dot(sm3_ctx *c, const uint32_t *w)
{
   unsigned n = c->p.ids[w[3]].comps;
   sm3_src  a = get(c, w[3]), b = get(c, w[4]), r;
   if (n > 2)
      r = op2(c, n == 3 ? S_DP3 : S_DP4, 1, a, b);
   else if (c->pixel)
      r = op3(c, S_DP2ADD, 1, a, b, immediate(0.0f, 1));
   else
      r = add(c, 1, mul(c, 1, lane(&a, 1), lane(&b, 1)), mul(c, 1, lane(&a, 0), lane(&b, 0)));
   c->val[w[2]] = r;
}

static void kill(sm3_ctx *c)
{
   unsigned k, d;
   sm3_src  cond = immediate(1.0f, 1);
   sm3_ins *i;
   for (k = 0; k < c->n_levels; k++)
   {
      sm3_src l = c->level[k].in_else ? opposite(c->level[k].cond) : c->level[k].cond;
      cond = k ? both(c, cond, l) : l;
   }
   if (c->two && sm2_known(c, &cond) == 0)
   {
      c->dead = 1;
      return;
   }
   if (cond.inv)
      cond.inv = 0;
   else
      cond = choose(c, 1, cond, immediate(-1.0f, 1), immediate(1.0f, 1));
   if (c->two)
   {
      /* (all by one instruction, at the end) */
      if (c->n_doomed < 4)
         c->doomed[c->n_doomed++] = cond;
      else
         c->doomed[3] = op2(c, S_MIN, 1, c->doomed[3], cond);
      c->dead = 1;
      return;
   }
   /* (a register of its own: the instruction reads it whole) */
   d = new_vreg(c, 4);
   c->vreg[d].fixed = 1;
   put(c, S_MOV, d, 0xf, 1)->s[0] = spread(&cond, 4);
   i = put(c, S_KILL, 0, 0, 1);
   i->s[0] = in_register(K_VREG, d, 4);
   c->dead = 1;
}

static void branch(sm3_ctx *c, const uint32_t *w, uint32_t merge)
{
   sm3_level *l;
   if (c->n_levels >= SM3_MAX_DEPTH || !merge)
   {
      SM3_FAIL(c);
      return;
   }
   l = &c->level[c->n_levels++];
   l->cond        = c->two && c->dead ? immediate(1.0f, 1) : get(c, w[1]);
   l->else_label  = w[3];
   l->merge_label = merge;
   l->in_else     = 0;
   l->dead[0]     = l->dead[1] = 0;
   l->outer_dead  = (uint8_t)c->dead;
   memcpy(l->before, c->now, c->n_slots * sizeof(c->now[0]));
   /* (a side known never to be taken is as one that ended in a kill) */
   if (c->two && sm2_known(c, &l->cond) == 0)
      c->dead = 1;
}

/* where two sides meet: what each left, chosen between */
static void meet(sm3_ctx *c, const sm3_level *l)
{
   const sm3_src *a = l->in_else ? l->then_ : c->now;
   const sm3_src *b = l->in_else ? c->now : l->before;
   unsigned k;
   if (l->dead[0] && l->dead[1])
   {
      c->dead = 1;
      return;
   }
   for (k = 0; k < c->n_slots; k++)
   {
      sm3_src x = a[k], y = b[k];
      if (l->dead[0] || !x.kind)
         c->now[k] = y;
      else if (l->dead[1] || !y.kind || same(&x, &y))
         c->now[k] = x;
      else if (x.inv != y.inv)
         c->now[k] = choose(c, x.n, l->cond, upright(c, x), upright(c, y));
      else
      {
         uint8_t inv = x.inv;
         x.inv = y.inv = 0;
         x = choose(c, x.n, l->cond, x, y);
         x.inv = inv;
         c->now[k] = x;
      }
   }
}

static void label(sm3_ctx *c, uint32_t id)
{
   while (c->n_levels)
   {
      sm3_level *l = &c->level[c->n_levels - 1];
      if (id == l->else_label && id != l->merge_label && !l->in_else)
      {
         l->dead[0] = (uint8_t)c->dead;
         l->in_else = 1;
         c->dead    = c->two && (l->outer_dead || sm2_known(c, &l->cond) == 1);
         memcpy(l->then_, c->now, c->n_slots * sizeof(c->now[0]));
         memcpy(c->now, l->before, c->n_slots * sizeof(c->now[0]));
         return;
      }
      if (id != l->merge_label)
         return;
      l->dead[l->in_else] = (uint8_t)c->dead;
      c->dead = 0;
      c->n_levels--;
      meet(c, l);
      if (l->outer_dead)
         c->dead = 1;
   }
}

static void write_out(sm3_ctx *c, unsigned type, unsigned reg, unsigned lanes, sm3_src v)
{
   sm3_ins *i = put(c, S_MOV, 0, lanes, 1);
   i->out  = (uint8_t)(1 + type);
   i->dst  = (uint16_t)reg;
   i->s[0] = v;
}

static void write_out_mul(sm3_ctx *c, unsigned reg, unsigned lanes, sm3_src a, sm3_src b)
{
   write_out(c, T_OUTPUT, reg, lanes, a);
   c->ins[c->n_ins - 1].op    = S_MUL;
   c->ins[c->n_ins - 1].n_src = 2;
   c->ins[c->n_ins - 1].s[1]  = b;
}

static void vertex_outputs(sm3_ctx *c)
{
   sm3_src  pos = immediate(0.0f, 4), clip = immediate(1.0f, 1), at, w, parts[4];
   unsigned i;
   for (i = 0; i < c->p.n_vars; i++)
   {
      uint32_t v = c->p.vars[i];
      if (storage(c, v) != SPVP_SC_OUTPUT || !c->now[c->slot[v] - 1].kind)
         continue;
      if (builtin(c, v) == SPVP_BI_POSITION)
         pos = c->now[c->slot[v] - 1];
      else if (builtin(c, v) == SPVP_BI_CLIP_DISTANCE)
         clip = c->now[c->slot[v] - 1];
   }
   w  = lane(&pos, 3);
   at = in_register(K_CONST, c->o->c_position, 4);
   parts[0] = add(c, 1, mul(c, 1, w, lane(&at, 0)), mul(c, 1, lane(&pos, 0), lane(&at, 3)));
   parts[1] = add(c, 1, mul(c, 1, w, lane(&at, 1)), mul(c, 1, lane(&pos, 1), lane(&at, 2)));
   parts[2] = lane(&pos, 2);
   if (c->o->depth == SM3_DEPTH_CLAMP)
      parts[2] = op2(c, S_MIN, 1, op2(c, S_MAX, 1, parts[2], immediate(0.0f, 1)), w);
   else if (c->o->depth == SM3_DEPTH_NEAR)
      parts[2] = op2(c, S_MAX, 1, parts[2], immediate(0.0f, 1));
   else if (c->o->depth == SM3_DEPTH_MIDDLE)
      parts[2] = mul(c, 1, w, immediate(0.5f, 1));
   parts[3] = w;
   if (c->two)
   {
      sm3_src to = in_register(K_CONST, c->two->screen, 4);
      sm3_src out = compose(c, 4, parts, 4), xy = pick(&out, 2, 0, 1, 1, 1);
      write_out(c, T_RASTOUT, 0, 0xf, out);
      parts[0] = add(c, 2, mul(c, 2, spread(&w, 2), pick(&to, 2, 2, 3, 3, 3)), mul(c, 2, xy, pick(&to, 2, 0, 1, 1, 1)));
      parts[1] = lane(&pos, 2);
      parts[2] = w;
      write_out(c, T_OUTPUT, SM2_AUX, 0xf, compose(c, 4, parts, 3));
   }
   else
      write_out(c, T_OUTPUT, 0, 0xf, compose(c, 4, parts, 4));
   for (i = 0; i < c->p.n_vars; i++)
   {
      uint32_t v = c->p.vars[i];
      unsigned loc = c->p.deco[v].location, n = c->p.ids[v].comps;
      sm3_src  x;
      if (storage(c, v) != SPVP_SC_OUTPUT || builtin(c, v) >= 0)
         continue;
      if (loc >= (c->two ? SM2_AUX : SM3_AUX) || (c->p.ids[v].flags & SPVP_F_FLAT))
      {
         SM3_FAIL(c);
         return;
      }
      c->in_comps[loc] = (uint8_t)n;
      x = c->now[c->slot[v] - 1];
      if (!x.kind)
         x = immediate(0.0f, n);
      if (is_linear(c, loc))
         write_out_mul(c, !c->two + loc, lanes_of(n), x, spread(&w, n));
      else
         write_out(c, T_OUTPUT, !c->two + loc, lanes_of(n), x);
   }
   if (c->two)
      return;
   parts[0] = w;
   parts[1] = clip;
   parts[2] = lane(&pos, 2);
   c->in_comps[SM3_AUX] = 3;
   write_out(c, T_OUTPUT, 1 + SM3_AUX, 7, compose(c, 3, parts, 3));
}

/* what an output is moved from: a register, whole and as it is */
static sm3_src sm2_held(sm3_ctx *c, unsigned n, sm3_src x)
{
   unsigned d, k;
   for (k = 0; k < n && x.swz[k] == k; k++)
      ;
   if (x.kind == K_VREG && k == n && !x.neg && !x.abs && c->vreg[x.reg].n == n)
      return x;
   d = new_vreg(c, n);
   put(c, S_MOV, d, lanes_of(n), 1)->s[0] = x;
   sm2_range(c, &x, &c->lo[d], &c->hi[d]);
   return in_register(K_VREG, d, n);
}

static void pixel_outputs(sm3_ctx *c)
{
   unsigned i;
   int colour = 0;
   if (c->n_doomed)
   {
      const unsigned d = new_vreg(c, 4);
      c->vreg[d].fixed = 1;
      for (i = 0; i < c->n_doomed; i++)
         put(c, S_MOV, d, i + 1 < c->n_doomed ? 1u << i : 15u & ~lanes_of(i), 1)->s[0] = spread(&c->doomed[i], 4);
      put(c, S_KILL, 0, 0, 1)->s[0] = in_register(K_VREG, d, 4);
   }
   for (i = 0; i < c->p.n_vars; i++)
   {
      uint32_t v = c->p.vars[i];
      sm3_src  x;
      if (storage(c, v) != SPVP_SC_OUTPUT)
         continue;
      x = c->now[c->slot[v] - 1];
      if (!x.kind)
         x = immediate(0.0f, c->p.ids[v].comps);
      if (builtin(c, v) == SPVP_BI_FRAG_DEPTH)
      {
         if (c->two && (x.kind != K_VREG || x.neg || x.abs))
            x = sm2_held(c, 1, x);
         write_out(c, T_DEPTHOUT, 0, 0xf, spread(&x, 4));
         c->info->writes_depth = 1;
      }
      else
      {
         if (x.n < 4 && x.n > 1)
            x = pick(&x, 4, 0, 1, x.n > 2 ? 2 : 1, x.n > 2 ? 2 : 1);
         if (c->two && c->p.deco[v].location)
            SM3_FAIL(c); /* (no draw there writes more than one) */
         x = spread(&x, 4);
         write_out(c, T_COLOROUT, c->p.deco[v].location, 0xf, c->two ? sm2_held(c, 4, x) : x);
         colour |= c->p.deco[v].location == 0;
      }
   }
   /* (a pixel shader must write its first colour) */
   if (!colour)
      write_out(c, T_COLOROUT, 0, 0xf, c->two ? sm2_held(c, 4, immediate(0.0f, 4)) : immediate(0.0f, 4));
}

static void translate(sm3_ctx *c)
{
   const uint32_t *words = c->p.w;
   uint32_t pending = 0;
   unsigned at;
   int      done = 0;

   if (c->pixel && c->o->clip)
   {
      /* the vertex shader's clip distance, below zero beyond the plane */
      unsigned d = new_vreg(c, 4);
      sm3_src  aux = in_register(K_INPUT, SM3_AUX, 3);
      c->vreg[d].fixed = 1;
      put(c, S_MOV, d, 0xf, 1)->s[0] = pick(&aux, 4, 1, 1, 1, 1);
      put(c, S_KILL, 0, 0, 1)->s[0] = in_register(K_VREG, d, 4);
   }

   for (at = c->p.code_begin; at < c->p.code_end && !c->failed && !done; )
   {
      unsigned len = words[at] >> 16, op = words[at] & 0xffffu, n, k;
      const uint32_t *w = words + at;
      sm3_src  a, b;
      at += len;

      if (op == 248) /* OpLabel */
      {
         label(c, w[1]);
         continue;
      }
      /* after a kill: only what leads to where the sides meet */
      if (c->dead && op != 247 && op != 250)
      {
         if (op == 253)
            done = 1;
         continue;
      }
      n = len > 2 && w[2] < c->p.bound ? c->p.ids[w[2]].comps : 1;
      memset(&a, 0, sizeof(a));
      memset(&b, 0, sizeof(b));
      /* the arithmetic: two operands of as many lanes as the result */
      if ((op >= 126 && op <= 138) || (op >= 166 && op <= 199))
      {
         a = get(c, w[3]);
         a = spread(&a, n);
         if (len > 4 && op != 169)
         {
            b = get(c, w[4]);
            b = spread(&b, n);
         }
      }

      switch (op)
      {
         case 54: /* OpFunction */
         case 59: /* OpVariable */
         case 249: /* OpBranch */
            break;
         case 247: /* OpSelectionMerge */
            pending = w[1];
            break;
         case 250: /* OpBranchConditional */
            branch(c, w, pending);
            pending = 0;
            break;
         case 252: /* OpKill */
            kill(c);
            break;
         case 253: /* OpReturn */
            done = 1;
            break;
         case 61: /* OpLoad */
            load(c, w[2], w[3]);
            break;
         case 62: /* OpStore */
         {
            int s = slot_of(c, w[1]);
            if (s >= 0)
               c->now[s] = get(c, w[2]);
            else
               SM3_FAIL(c);
            break;
         }
         case 65: /* OpAccessChain */
         {
            sm3_ptr *pt = &c->ptr[w[2]];
            pt->var    = w[3];
            pt->count  = (uint8_t)(len - 4);
            pt->idx[0] = len > 4 ? w[4] : 0;
            pt->idx[1] = len > 5 ? w[5] : 0;
            if (len < 5 || len > 6 || w[3] >= c->p.bound || c->p.ids[w[3]].kind != SPVP_VARIABLE)
               SM3_FAIL(c);
            break;
         }
         case 79: /* OpVectorShuffle of one vector */
            a = get(c, w[3]);
            if (w[3] != w[4] || len < 7)
               SM3_FAIL(c);
            else
               c->val[w[2]] = pick(&a, n, w[5], w[6], len > 7 ? w[7] : w[6], len > 8 ? w[8] : w[len - 1]);
            break;
         case 81: /* OpCompositeExtract */
            a = get(c, w[3]);
            c->val[w[2]] = lane(&a, w[4]);
            break;
         case 80: /* OpCompositeConstruct */
         {
            sm3_src parts[4];
            for (k = 0; k < len - 3 && k < 4; k++)
               parts[k] = get(c, w[3 + k]);
            c->val[w[2]] = compose(c, n, parts, k);
            break;
         }
         case 100: /* OpImage */
            c->image[w[2]] = (uint8_t)(1 + (sampler_of(c, w[3]), c->image[w[3]] - 1));
            break;
         case 87: /* OpImageSampleImplicitLod */
            a = get(c, w[4]);
            if (len > 6 && (!c->two || w[5] != 1))
               SM3_FAIL(c);
            else if (len > 6)
            {
               /* the level the sampler picks, moved: the fourth coordinate */
               sm3_src parts[3];
               parts[0] = pick(&a, 2, 0, 1, 1, 1);
               parts[1] = immediate(0.0f, 1);
               parts[2] = get(c, w[6]);
               c->val[w[2]] = sampled(c, S_TEXLDB, sampler_of(c, w[3]), plain(c, compose(c, 4, parts, 3)));
            }
            else
               c->val[w[2]] = sampled(c, S_TEX, sampler_of(c, w[3]), plain(c, a));
            break;
         case 88: /* OpImageSampleExplicitLod */
            c->val[w[2]] = sample_level(c, sampler_of(c, w[3]), get(c, w[4]), get(c, w[6]), 0);
            break;
         case 95: /* OpImageFetch */
            fetch(c, w);
            break;
         case 103: /* OpImageQuerySizeLod */
            a = size_of(c, sampler_of(c, w[3]), get(c, w[4]));
            c->val[w[2]] = pick(&a, 2, 0, 1, 1, 1);
            break;
         case 104: /* OpImageQuerySize */
            SM3_FAIL(c); /* (a multisampled or a storage image) */
            break;
         case 110: /* OpConvertFToS */
            a = get(c, w[3]);
            c->val[w[2]] = truncated(c, n, a);
            break;
         case 111: /* OpConvertSToF */
         case 124: /* OpBitcast, of an integer to an integer */
            if (op == 124 && (c->p.ids[w[3]].scalar == SPVP_FLOAT || c->p.ids[w[2]].scalar == SPVP_FLOAT))
               SM3_FAIL(c);
            c->val[w[2]] = get(c, w[3]);
            break;
         case 126: /* OpSNegate */
         case 127: /* OpFNegate */
            c->val[w[2]] = negated(a);
            break;
         case 128: /* OpIAdd */
         case 129: /* OpFAdd */
            c->val[w[2]] = add(c, n, a, b);
            break;
         case 130: /* OpISub */
         case 131: /* OpFSub */
            c->val[w[2]] = sub(c, n, a, b);
            break;
         case 132: /* OpIMul */
         case 133: /* OpFMul */
            c->val[w[2]] = mul(c, n, a, b);
            break;
         case 135: /* OpSDiv, by a power of two: exact before it is cut */
            if (!all_are(&b, b.imm[0]) || !power_of_two(b.imm[0]))
               SM3_FAIL(c);
            else
               c->val[w[2]] = truncated(c, n, mul(c, n, a, immediate(1.0f / b.imm[0], n)));
            break;
         case 138: /* OpSRem: a - b * the quotient cut. A half more on top
                    * brings no quotient of whole numbers to the next one,
                    * and none that is whole below itself. */
         {
            sm3_src q = b;
            if (b.kind == K_IMM)
               for (k = 0; k < 4; k++)
                  q.imm[k] = 1.0f / (b.imm[k] < 0.0f ? -b.imm[k] : b.imm[k]);
            else
               q = by_lane(c, S_RCP, n, absolute(b), NULL);
            q = mul(c, n, add(c, n, absolute(a), immediate(0.5f, n)), q);
            q = sub(c, n, absolute(a), mul(c, n, absolute(b), floor_of(c, n, q)));
            c->val[w[2]] = choose(c, n, a, q, negated(q));
            break;
         }
         case 136: /* OpFDiv */
            divide(c, w, n, a, get(c, w[4]));
            break;
         case 148: /* OpDot */
            dot(c, w);
            break;
         case 155: /* OpAll */
         {
            unsigned m = c->p.ids[w[3]].comps;
            a = get(c, w[3]);
            b = lane(&a, 0);
            for (k = 1; k < m; k++)
               b = both(c, b, lane(&a, k));
            c->val[w[2]] = b;
            break;
         }
         case 166: c->val[w[2]] = either(c, a, b); break;
         case 167: c->val[w[2]] = both(c, a, b); break;
         case 168: c->val[w[2]] = opposite(a); break;
         case 169: /* OpSelect */
            if (c->p.ids[w[2]].scalar == SPVP_BOOL)
               SM3_FAIL(c);
            else
               c->val[w[2]] = choose(c, n, a, get(c, w[4]), get(c, w[5]));
            break;
         case 170: /* OpIEqual */
         case 180: /* OpFOrdEqual */
            c->val[w[2]] = equal(c, n, a, b);
            break;
         case 171: /* OpINotEqual */
         case 183: /* OpFUnordNotEqual */
            c->val[w[2]] = opposite(equal(c, n, a, b));
            break;
         case 173: /* a > b */
         case 186:
            c->val[w[2]] = opposite(at_least(c, n, b, a));
            break;
         case 175: /* a >= b */
         case 190:
            c->val[w[2]] = at_least(c, n, a, b);
            break;
         case 177: /* a < b */
         case 184:
            c->val[w[2]] = opposite(at_least(c, n, a, b));
            break;
         case 179: /* a <= b */
         case 188:
            c->val[w[2]] = at_least(c, n, b, a);
            break;
         case 195: /* OpShiftRightArithmetic */
            if (!all_are(&b, b.imm[0]) || b.imm[0] < 0.0f || b.imm[0] > 23.0f)
               SM3_FAIL(c);
            else
               c->val[w[2]] = floor_of(c, n, mul(c, n, a, immediate(1.0f / (float)(1u << (unsigned)b.imm[0]), n)));
            break;
         case 199: /* OpBitwiseAnd */
            if (!all_are(&b, b.imm[0]) || b.imm[0] < 1.0f)
               SM3_FAIL(c);
            else
            {
               c->val[w[2]]  = masked(c, n, a, (uint32_t)b.imm[0]);
               c->bits[w[2]] = (uint8_t)(b.imm[0] < 8.0f ? 3 : 0);
            }
            break;
         case 197: /* OpBitwiseOr */
            if (c->bits[w[4]])
               c->val[w[2]] = joined(c, n, a, b);
            else if (c->bits[w[3]])
               c->val[w[2]] = joined(c, n, b, a);
            else
               SM3_FAIL(c);
            break;
         case 207: /* OpDPdx */
         case 208: /* OpDPdy */
            if (c->two && !c->two->gradients)
            {
               SM3_FAIL(c);
               break;
            }
            a = plain(c, get(c, w[3]));
            c->val[w[2]] = op1(c, op == 207 ? S_DSX : S_DSY, n, a);
            break;
         case 209: /* OpFwidth */
            if (c->two && !c->two->gradients)
            {
               SM3_FAIL(c);
               break;
            }
            a = plain(c, get(c, w[3]));
            b = op1(c, S_DSX, n, a);
            a = op1(c, S_DSY, n, a);
            c->val[w[2]] = op2(c, S_ADD, n, absolute(b), absolute(a));
            break;
         case 12: /* OpExtInst */
            if (w[3] != c->p.glsl)
               SM3_FAIL(c);
            else
               ext_inst(c, w);
            break;
         default:
            SM3_FAIL(c);
            break;
      }
   }
   if (c->failed)
      return;
   if (c->n_levels)
      SM3_FAIL(c);
   else if (c->pixel)
      pixel_outputs(c);
   else
      vertex_outputs(c);
}

#define SM3_NEAR 12
typedef struct sm3_reach
{
   sm3_ins  ins[SM3_NEAR];
   unsigned count, window;
} sm3_reach;

/* ---- after: dropped, put in reach, given registers ---- */

/* the lanes of source @k an instruction reads */
static unsigned lanes_read(const sm3_ins *i, unsigned k)
{
   switch (i->op)
   {
      case S_DP3:    return 7;
      case S_DP4:    return 15;
      case S_DP2ADD: return k < 2 ? 3 : 1;
      case S_TEX: case S_TEXLDD: return 3;
      case S_TEXLDB: return 11;
      case S_TEXLDL:
      case S_KILL:   return 15;
      case S_SINCOS: return k ? 15 : 1;
      default:       return i->lanes;
   }
}

static unsigned comps_read(const sm3_ins *i, unsigned k)
{
   unsigned l = lanes_read(i, k), j, m = 0;
   for (j = 0; j < 4; j++)
      if (l & (1u << j))
         m |= 1u << i->s[k].swz[j];
   return m;
}

static void drop_unread(sm3_ctx *c)
{
   unsigned at, k;
   for (k = 0; k < c->n_vregs; k++)
      c->vreg[k].live = 0;
   for (at = c->n_ins; at-- > 0; )
   {
      sm3_ins *i = &c->ins[at];
      if (i->op == S_DEAD)
         continue;
      if (!i->out && i->op != S_KILL)
      {
         i->lanes &= c->vreg[i->dst].live;
         if (!i->lanes)
         {
            i->op = S_DEAD;
            continue;
         }
      }
      for (k = 0; k < i->n_src; k++)
         if (i->s[k].kind == K_VREG)
            c->vreg[i->s[k].reg].live |= (uint8_t)comps_read(i, k);
   }
}

/* A value brought between 0 and 1 that nothing else reads: by the
 * instruction that makes it */
static void clamp_where_made(sm3_ctx *c)
{
   unsigned at, k;
   for (k = 0; k < c->n_vregs; k++)
      c->vreg[k].first = c->vreg[k].last = 0; /* writers, readers */
   for (at = 0; at < c->n_ins; at++)
   {
      const sm3_ins *i = &c->ins[at];
      if (i->op == S_DEAD)
         continue;
      if (!i->out && i->op != S_KILL)
      {
         c->vreg[i->dst].first++;
         /* (the one put last can be gone by now) */
         c->vreg[i->dst].def = at;
      }
      for (k = 0; k < i->n_src; k++)
         if (i->s[k].kind == K_VREG)
            c->vreg[i->s[k].reg].last++;
   }
   for (at = 0; at < c->n_ins; at++)
   {
      sm3_ins *i = &c->ins[at], *by;
      const sm3_vreg *v;
      if (i->op != S_MOV || !i->sat || i->s[0].kind != K_VREG || i->s[0].neg || i->s[0].abs)
         continue;
      v  = &c->vreg[i->s[0].reg];
      by = &c->ins[v->def];
      if (v->first != 1 || v->last != 1 || by->op == S_TEX || by->op == S_TEXLDL || by->op == S_SINCOS
            || by->op == S_TEXLDD || by->op == S_TEXLDB)
         continue;
      by->sat = 1;
      i->sat  = 0;
   }
}

/* the constants an instruction gives itself, in one register of the pool:
 * 0, or -1 where they are more than four */
static int pooled(sm3_ctx *c, sm3_ins *i)
{
   float    want[12];
   unsigned n = 0, k, j, p, first = c->o->c_free;
   for (k = 0; k < i->n_src; k++)
      if (i->s[k].kind == K_IMM)
         for (j = 0; j < 4; j++)
            if (lanes_read(i, k) & (1u << j))
            {
               for (p = 0; p < n && memcmp(&want[p], &i->s[k].imm[j], 4); p++)
                  ;
               if (p == n)
                  want[n++] = i->s[k].imm[j];
            }
   if (!n)
      return 0;
   if (n > 4)
      return -1;
   for (p = 0; p < c->n_pool; p++)
   {
      unsigned missing = 0;
      for (k = 0; k < n; k++)
      {
         for (j = 0; j < c->pool_n[p] && memcmp(&c->pool[p][j], &want[k], 4); j++)
            ;
         missing += j == c->pool_n[p];
      }
      if (c->pool_n[p] + missing <= 4)
         break;
   }
   if (p == c->n_pool)
   {
      if (first + p >= 224)
      {
         SM3_FAIL(c);
         return 0;
      }
      /* (written whole, whatever of it is used) */
      memset(c->pool[p], 0, sizeof(c->pool[p]));
      c->n_pool++;
   }
   for (k = 0; k < n; k++)
   {
      for (j = 0; j < c->pool_n[p] && memcmp(&c->pool[p][j], &want[k], 4); j++)
         ;
      if (j == c->pool_n[p])
         c->pool[p][c->pool_n[p]++] = want[k];
   }
   for (k = 0; k < i->n_src; k++)
      if (i->s[k].kind == K_IMM)
      {
         sm3_src *s = &i->s[k];
         unsigned l = lanes_read(i, k);
         for (j = 0; j < 4; j++)
         {
            unsigned q;
            for (q = 0; q < c->pool_n[p] && memcmp(&c->pool[p][q], &s->imm[j], 4); q++)
               ;
            s->swz[j] = (uint8_t)((l & (1u << j)) && q < 4 ? q : 0);
         }
         s->kind = K_CONST;
         s->reg  = (uint16_t)(first + p);
      }
   return 0;
}

/* @was in a register: the one a move not long before left it in, or a
 * move here. m->window: how many moves back are looked at. */
static sm3_src moved(sm3_ctx *c, sm3_reach *m, sm3_src was, unsigned lanes, unsigned *to)
{
   sm3_src  r;
   sm3_ins *i;
   unsigned k, j, d;
   uint8_t  neg = was.neg, abs_ = was.abs;
   was.neg = was.abs = 0;
   for (k = 0; k < m->window && k < m->count; k++)
   {
      const sm3_ins *b = &m->ins[(m->count - 1 - k) % SM3_NEAR];
      if (b->s[0].kind != was.kind || b->s[0].reg != was.reg || (lanes & ~(unsigned)b->lanes))
         continue;
      for (j = 0; j < 4 && (!(lanes & (1u << j)) || b->s[0].swz[j] == was.swz[j]); j++)
         ;
      if (j == 4)
         break;
   }
   if (k < m->window && k < m->count)
      d = m->ins[(m->count - 1 - k) % SM3_NEAR].dst;
   else
   {
      c->n_ins = *to;
      d = new_vreg(c, 4);
      i = put(c, S_MOV, d, lanes, 1);
      i->s[0] = was;
      m->ins[m->count++ % SM3_NEAR] = *i;
      *to = c->n_ins;
   }
   r = in_register(K_VREG, d, 4);
   r.neg = neg;
   r.abs = abs_;
   return r;
}

/* One constant register and one input register an instruction: the others
 * are moved to a register before it. The instructions are written again
 * from the back of the array. */
static void put_in_reach(sm3_ctx *c, unsigned near_)
{
   sm3_reach m;
   static const uint8_t kinds[2] = { K_CONST, K_INPUT };
   unsigned from, to = 0, n = c->n_ins, start = SM3_MAX_INS - n, k, kind;
   if (n * 2 > SM3_MAX_INS)
   {
      SM3_FAIL(c);
      return;
   }
   m.count  = 0;
   m.window = near_;
   memmove(&c->ins[start], &c->ins[0], n * sizeof(c->ins[0]));
   for (from = start; from < SM3_MAX_INS && !c->failed; from++)
   {
      sm3_ins i = c->ins[from];
      if (i.op == S_DEAD)
         continue;
      if (to + 4 > from)
      {
         SM3_FAIL(c);
         return;
      }
      while (pooled(c, &i))
      {
         /* one of them first, by itself */
         for (k = 0; i.s[k].kind != K_IMM; k++)
            ;
         {
            sm3_ins alone;
            memset(&alone, 0, sizeof(alone));
            alone.op    = S_MOV;
            alone.n_src = 1;
            alone.lanes = (uint8_t)lanes_read(&i, k);
            alone.s[0]  = i.s[k];
            pooled(c, &alone);
            i.s[k] = moved(c, &m, alone.s[0], alone.lanes, &to);
         }
      }
      for (kind = 0; kind < 2; kind++)
      {
         for (k = 1; k < i.n_src; k++)
         {
            unsigned j;
            if (i.s[k].kind != kinds[kind])
               continue;
            for (j = 0; j < k && !(i.s[j].kind == i.s[k].kind && i.s[j].reg != i.s[k].reg); j++)
               ;
            if (j < k)
            {
               /* (the instruction's own constants rather: more read them) */
               if (kind == 0 && i.s[j].reg >= c->o->c_free && i.s[k].reg < c->o->c_free)
                  i.s[j] = moved(c, &m, i.s[j], lanes_read(&i, j), &to);
               else
                  i.s[k] = moved(c, &m, i.s[k], lanes_read(&i, k), &to);
               k = 0;
            }
         }
      }
      c->ins[to++] = i;
   }
   c->n_ins = to;
}

/* ---- shader model 2: fewer instructions, and ones it has ---- */

/* The swizzles arithmetic has there, a component each: all in place, one
 * four times, or the rotations and the reverse */
static const uint8_t sm2_swizzles[8][4] = {
   { 0, 1, 2, 3 }, { 0, 0, 0, 0 }, { 1, 1, 1, 1 }, { 2, 2, 2, 2 }, { 3, 3, 3, 3 }, { 1, 2, 0, 3 }, { 2, 0, 1, 3 }, { 3, 2, 1, 0 }
};

/* the one that has @at in the components of @mask; NULL: none */
static const uint8_t *sm2_swizzle(const uint8_t *at, unsigned mask)
{
   unsigned i, j;
   for (i = 0; i < 8; i++)
   {
      for (j = 0; j < 4 && (!(mask & (1u << j)) || sm2_swizzles[i][j] == at[j]); j++)
         ;
      if (j == 4)
         return sm2_swizzles[i];
   }
   return NULL;
}

/* does @op the same to each lane, whichever it is */
static int sm2_by_lane(unsigned op)
{
   return op == S_MOV || op == S_ADD || op == S_MAD || op == S_MUL || op == S_MIN || op == S_MAX || op == S_FRC
      || op == S_CMP || op == S_ABS;
}

/* writes one value to every lane it writes */
static int sm2_replicates(unsigned op)
{
   return op == S_RCP || op == S_EXP || op == S_LOG || op == S_POW || op == S_DP3 || op == S_DP4 || op == S_DP2ADD;
}

/* reads whole registers, their lanes in place */
static int sm2_samples(unsigned op) { return op == S_TEX || op == S_TEXLDD || op == S_TEXLDB; }
static int sm2_whole(const sm3_ins *i) { return sm2_samples(i->op) || i->op == S_KILL; }

/* whether instruction @q reads lanes @lanes of value @v */
static int sm2_reads(const sm3_ins *q, unsigned v, unsigned lanes)
{
   unsigned k;
   for (k = 0; k < q->n_src && q->op != S_DEAD; k++)
      if (q->s[k].kind == K_VREG && q->s[k].reg == v && (comps_read(q, k) & lanes))
         return 1;
   return 0;
}

/* A value moved into another: made there to begin with, and read there */
static void sm2_settle(sm3_ctx *c)
{
   unsigned at, q, k, j, def, writes;
   for (at = 0; at < c->n_ins; at++)
   {
      sm3_ins *i = &c->ins[at], *by;
      unsigned from, to, taken = 0, others = 0, bad = 0, whole = 0;
      uint8_t  where[4];          /* a lane of the old one in the new */
      if (i->op != S_MOV || i->out || i->s[0].kind != K_VREG || i->s[0].neg || i->s[0].abs)
         continue;
      from = i->s[0].reg;
      to   = i->dst;
      if (from == to)
         continue;
      memset(where, 0xff, sizeof(where));
      for (j = 0; j < 4; j++)
         if (i->lanes & (1u << j))
         {
            const unsigned l = i->s[0].swz[j];
            taken |= 1u << l;
            /* (in place rather than elsewhere) */
            if (where[l] == 0xff || j == l)
               where[l] = (uint8_t)j;
         }
      for (writes = 0, def = 0, q = 0; q < c->n_ins; q++)
         if (c->ins[q].op != S_DEAD && c->ins[q].op != S_KILL && !c->ins[q].out && c->ins[q].dst == from)
         {
            writes++;
            def = q;
         }
      by = &c->ins[def];
      for (q = 0; q < c->n_ins; q++)
         if (sm2_samples(c->ins[q].op) && c->ins[q].dst == to && (q > def || sm2_samples(by->op)))
            bad = 1; /* (it would write over this) */
      if (writes != 1 || by->op == S_SINCOS || (by->sat && i->sat))
         continue;
      for (q = 0; q < c->n_ins; q++)
      {
         const sm3_ins *r = &c->ins[q];
         if (q == at || r->op == S_DEAD)
            continue;
         for (k = 0; k < r->n_src; k++)
         {
            unsigned read;
            if (r->s[k].kind != K_VREG || r->s[k].reg != from)
               continue;
            read = comps_read(r, k);
            others++;
            if (read & ~taken)
               bad = 1;
            if (sm2_whole(r) || (r->out && r->out != 1 + T_DEPTHOUT))
               for (j = 0; j < 4; j++)
                  if ((read & (1u << j)) && where[j] != j)
                     bad = 1;
            if (sm2_whole(r))
               whole = 1;
         }
      }
      if (bad || (i->sat && others))
         continue;
      if (sm2_samples(by->op))
      {
         /* it writes all four: what else is there comes after it */
         if (i->sat || c->vreg[to].n < 2)
            continue;
         for (j = 0; j < 4; j++)
            if ((i->lanes & (1u << j)) && i->s[0].swz[j] != j)
               bad = 1;
         for (q = 0; q < def; q++)
            if (c->ins[q].op != S_DEAD && c->ins[q].op != S_KILL && !c->ins[q].out && c->ins[q].dst == to)
               bad = 1;
         if (bad)
            continue;
         by->dst             = (uint16_t)to;
         c->vreg[to].n       = 4;
         c->vreg[to].fixed   = 1;
      }
      else
      {
         sm3_ins was = *by;
         if (!sm2_by_lane(by->op) && !sm2_replicates(by->op))
            continue;
         by->dst   = (uint16_t)to;
         by->lanes = i->lanes;
         by->sat  |= i->sat;
         for (k = 0; k < by->n_src; k++)
         {
            const unsigned first = i->s[0].swz[i->lanes & 1 ? 0 : i->lanes & 2 ? 1 : i->lanes & 4 ? 2 : 3];
            if (by->op == S_DP3 || by->op == S_DP4 || by->op == S_DP2ADD)
               break;
            for (j = 0; j < 4; j++)
            {
               const unsigned l = (i->lanes & (1u << j)) ? i->s[0].swz[j] : first;
               by->s[k].swz[j] = was.s[k].swz[l];
               by->s[k].imm[j] = was.s[k].imm[l];
            }
         }
      }
      if (whole)
         c->vreg[to].fixed = 1;
      for (q = 0; q < c->n_ins; q++)
      {
         sm3_ins *r = &c->ins[q];
         for (k = 0; q != at && k < r->n_src; k++)
            if (r->s[k].kind == K_VREG && r->s[k].reg == from)
            {
               r->s[k].reg = (uint16_t)to;
               for (j = 0; j < 4; j++)
                  r->s[k].swz[j] = where[r->s[k].swz[j] & 3] == 0xff ? where[i->s[0].swz[i->lanes & 1 ? 0 : i->lanes & 2 ? 1
                        : i->lanes & 4 ? 2 : 3]] : where[r->s[k].swz[j] & 3];
            }
      }
      c->vreg[to].def = def;
      i->op = S_DEAD;
      i->n_src = 0;
   }
}

/* what a source of @p and one of @q are, for an instruction that does both */
static int sm2_alike(const sm3_ctx *c, const sm3_ins *p, unsigned kp, const sm3_ins *q, unsigned kq)
{
   const sm3_src *a = &p->s[kp], *b = &q->s[kq];
   uint8_t  at[4];
   unsigned j;
   if (a->kind != b->kind)
      return 0;
   if (a->kind == K_IMM)
      return 1;
   if (a->reg != b->reg || a->neg != b->neg || a->abs != b->abs)
      return 0;
   if (!c->tidy)
      return 1;
   for (j = 0; j < 4; j++)
      at[j] = (p->lanes & (1u << j)) ? a->swz[j] : b->swz[j];
   return sm2_swizzle(at, p->lanes | q->lanes) != NULL;
}

/* Two instructions that do the same to lanes of one value: one. The
 * combiner's colour and alpha often are. */
static void sm2_pair(sm3_ctx *c)
{
   unsigned p, q, k, j;
   for (p = 0; p < c->n_ins; p++)
   {
      sm3_ins *a = &c->ins[p];
      if (a->op == S_DEAD || a->out || !sm2_by_lane(a->op))
         continue;
      for (q = p + 1; q < c->n_ins; q++)
      {
         sm3_ins *b = &c->ins[q];
         unsigned swap;
         if (b->op != a->op || b->out || b->dst != a->dst || b->sat != a->sat || (b->lanes & a->lanes))
         {
            /* (nothing that reads the first's may come before both) */
            if (sm2_reads(b, a->dst, a->lanes))
               break;
            continue;
         }
         if (sm2_reads(b, a->dst, a->lanes))
            break;
         for (swap = 0; swap < 2; swap++)
         {
            if (swap && a->op != S_ADD && a->op != S_MUL && a->op != S_MAD)
               break;
            for (k = 0; k < a->n_src && sm2_alike(c, a, k, b, swap && k < 2 ? k ^ 1 : k); k++)
               ;
            if (k == a->n_src)
               break;
         }
         if (swap == 2 || k < a->n_src)
            continue;
         for (k = 0; k < a->n_src; k++)
         {
            const sm3_src *s = &b->s[swap && k < 2 ? k ^ 1 : k];
            for (j = 0; j < 4; j++)
               if (b->lanes & (1u << j))
               {
                  a->s[k].swz[j] = s->swz[j];
                  a->s[k].imm[j] = s->imm[j];
               }
         }
         a->lanes |= b->lanes;
         *b = *a;
         a->op    = S_DEAD;
         a->n_src = 0;
         c->vreg[b->dst].def = q;
         break;
      }
   }
}

/* ---- */

typedef struct sm2_reach
{
   sm3_reach near_;
   unsigned  to;        /* where the next instruction goes */
   unsigned  from;      /* and where they are taken from */
} sm2_reach;

static void sm2_emit(sm3_ctx *c, sm2_reach *m, const sm3_ins *i)
{
   if (m->to + 1 > m->from)
   {
      SM3_FAIL(c);
      return;
   }
   c->ins[m->to++] = *i;
}

/* one of @i's operands into a register of its own first, by @op */
static void sm2_aside(sm3_ctx *c, sm2_reach *m, sm3_ins *i, unsigned k, unsigned op);

/* The constants of @i in one register: where its uniforms and immediates
 * have at most four values between them, and room where the swizzles want
 * them, one is worked out ahead that has them all. 0: they have not. */
static int sm2_fused(sm3_ctx *c, sm3_ins *i)
{
   sm3_src  want[4];
   uint8_t  filled = 0, at[3][4];
   unsigned k, j, l, pass;
   sm3_src  r;
   memset(want, 0, sizeof(want));
   memset(at, 0, sizeof(at));
   /* those of several values first, which stay in place, then the single
    * ones wherever there is room */
   for (pass = 0; pass < 2; pass++)
      for (k = 0; k < i->n_src; k++)
      {
         const unsigned read = lanes_read(i, k);
         unsigned single = 1, first = 0;
         if (!sm2_is_ahead(&i->s[k]))
            continue;
         while (!(read & (1u << first)))
            first++;
         for (j = 0; j < 4; j++)
            if (read & (1u << j))
            {
               const sm3_src a = lane(&i->s[k], j), b = lane(&i->s[k], first);
               single &= (unsigned)same(&a, &b);
            }
         if (single != pass)
            continue;
         for (j = 0; j < 4; j++)
         {
            sm3_src v = lane(&i->s[k], single ? first : j);
            if (single ? j > 0 : !(read & (1u << j)))
               continue;
            v.neg = v.abs = 0;
            if (single)
            {
               for (l = 0; l < 4 && !((filled & (1u << l)) && same(&want[l], &v)); l++)
                  ;
               for (; l == 4 && filled != 15; )
                  for (l = 0; filled & (1u << l); l++)
                     ;
               if (l == 4)
                  return 0;
               memset(at[k], (int)l, 4);
            }
            else
            {
               l = j;
               if ((filled & (1u << l)) && !same(&want[l], &v))
                  return 0;
               at[k][j] = (uint8_t)l;
            }
            want[l]  = v;
            filled  |= (uint8_t)(1u << l);
         }
      }
   for (j = 0; j < 4; j++)
      if (!(filled & (1u << j)))
         want[j] = immediate(0.0f, 1);
   r = sm2_gathered(c, 4, want, 1);
   if (!r.kind)
      return 0;
   for (k = 0; k < i->n_src; k++)
      if (sm2_is_ahead(&i->s[k]))
      {
         i->s[k].kind = K_CONST;
         i->s[k].reg  = r.reg;
         memcpy(i->s[k].swz, at[k], 4);
      }
   return 1;
}

/* the immediates of @i from the pool: as pooled, but where the swizzles
 * have them */
static int sm2_pooled(sm3_ctx *c, sm3_ins *i)
{
   unsigned p, k, j, l;
   if (!c->tidy)
      return pooled(c, i);
   for (p = 0; p <= c->n_pool; p++)
   {
      float   v[4];
      uint8_t have[4], at[3][4];
      unsigned pass, ok = 1, any = 0;
      if (p >= 224u - c->o->c_free)
      {
         SM3_FAIL(c);
         return 0;
      }
      for (j = 0; j < 4; j++)
      {
         have[j] = p < c->n_pool && ((c->pool_n[p] >> j) & 1);
         v[j]    = have[j] ? c->pool[p][j] : 0.0f;
      }
      memset(at, 0, sizeof(at));
      for (pass = 0; pass < 2 && ok; pass++)
         for (k = 0; k < i->n_src && ok; k++)
         {
            const unsigned read = lanes_read(i, k);
            unsigned single = 1, first = 0;
            if (i->s[k].kind != K_IMM)
               continue;
            any = 1;
            while (!(read & (1u << first)))
               first++;
            for (j = 0; j < 4; j++)
               if ((read & (1u << j)) && memcmp(&i->s[k].imm[j], &i->s[k].imm[first], 4))
                  single = 0;
            if (single != pass)
               continue;
            if (single)
            {
               for (l = 0; l < 4 && !(have[l] && !memcmp(&v[l], &i->s[k].imm[first], 4)); l++)
                  ;
               if (l == 4)
                  for (l = 0; l < 4 && have[l]; l++)
                     ;
               if (l == 4)
                  ok = 0;
               else
               {
                  have[l] = 1;
                  v[l]    = i->s[k].imm[first];
                  memset(at[k], (int)l, 4);
               }
            }
            else
               for (j = 0; j < 4 && ok; j++)
                  if (read & (1u << j))
                  {
                     if (have[j] && memcmp(&v[j], &i->s[k].imm[j], 4))
                        ok = 0;
                     have[j]  = 1;
                     v[j]     = i->s[k].imm[j];
                     at[k][j] = (uint8_t)j;
                  }
         }
      if (!any)
         return 0;
      if (!ok)
      {
         if (p == c->n_pool)
            return -1;
         continue;
      }
      if (p == c->n_pool)
      {
         c->n_pool++;
         c->pool_n[p] = 0;
      }
      for (j = 0; j < 4; j++)
      {
         c->pool[p][j] = v[j];
         c->pool_n[p] |= (uint8_t)(have[j] << j);
      }
      for (k = 0; k < i->n_src; k++)
         if (i->s[k].kind == K_IMM)
         {
            i->s[k].kind = K_CONST;
            i->s[k].reg  = (uint16_t)(c->o->c_free + p);
            memcpy(i->s[k].swz, at[k], 4);
         }
      return 0;
   }
   return -1;
}

/* whether operand @k's lanes are where @i can read them */
static int sm2_swizzled(const sm3_ctx *c, const sm3_ins *i, unsigned k, unsigned lanes)
{
   if (!c->tidy || i->s[k].kind == K_IMM)
      return 1;
   if (sm2_by_lane(i->op))
      return sm2_swizzle(i->s[k].swz, lanes) != NULL;
   if (i->op == S_DP3 || i->op == S_DP4)
      return sm2_swizzle(i->s[k].swz, lanes_read(i, k)) != NULL;
   if (i->op == S_DP2ADD)
      return k == 2 || sm2_swizzle(i->s[k].swz, 3) != NULL;
   return 1;
}

/* The two registers the sine instruction there wants its series in */
static sm3_src sm2_series(sm3_ctx *c, unsigned which)
{
   static const float series[2][4] = {
      { -1.5500992e-006f, -2.1701389e-005f, 0.0026041667f, 0.00026041668f },
      { -0.020833334f, -0.12500000f, 1.0f, 0.50000000f }
   };
   unsigned p;
   for (p = 0; p < c->n_pool && memcmp(c->pool[p], series[which], sizeof(series[which])); p++)
      ;
   if (p >= 224u - c->o->c_free)
   {
      SM3_FAIL(c);
      p = 0;
   }
   else if (p == c->n_pool)
   {
      memcpy(c->pool[p], series[which], sizeof(series[which]));
      c->pool_n[p] = c->tidy ? 15 : 4;
      c->n_pool++;
   }
   return in_register(K_CONST, c->o->c_free + p, 4);
}

/* @i written with what the device can read at once: its constants in one
 * register, its inputs too, no modifier but the sign, and only the
 * swizzles there are */
static void sm2_put(sm3_ctx *c, sm2_reach *m, sm3_ins i)
{
   unsigned k, j, consts, regs, creg, vreg, guard;
   if (c->failed)
      return;
   for (k = 0; k < i.n_src; k++)
      if (i.s[k].abs && i.s[k].kind != K_IMM)
         sm2_aside(c, m, &i, k, S_ABS);
   if (sm2_whole(&i) || i.op == S_SINCOS)
   {
      if (i.op == S_SINCOS && i.s[0].kind != K_VREG)
         sm2_aside(c, m, &i, 0, S_MOV);
      if (i.op == S_SINCOS && i.n_src == 1)
      {
         i.n_src = 3;
         i.s[1]  = sm2_series(c, 0);
         i.s[2]  = sm2_series(c, 1);
      }
      sm2_emit(c, m, &i);
      return;
   }
   /* a constant's lanes are put in place ahead */
   for (k = 0; k < i.n_src; k++)
      if (i.s[k].kind == K_CONST && !sm2_swizzled(c, &i, k, i.lanes))
      {
         sm3_src each[4], v;
         const unsigned read = lanes_read(&i, k);
         for (j = 0; j < 4; j++)
         {
            each[j] = (read & (1u << j)) ? lane(&i.s[k], j) : immediate(0.0f, 1);
            each[j].neg = 0;
         }
         v = sm2_gathered(c, 4, each, 1);
         if (v.kind)
         {
            v.neg   = i.s[k].neg;
            v.n     = i.s[k].n;
            i.s[k]  = v;
         }
      }
   for (k = 0; k < i.n_src; k++)
      if (!sm2_swizzled(c, &i, k, i.lanes))
         break;
   if (k < i.n_src && sm2_by_lane(i.op))
   {
      /* in parts, the largest first */
      unsigned part, best = 0;
      for (part = 1; part < 16; part++)
      {
         if ((part & ~(unsigned)i.lanes) || 4 - (part & 1) - ((part >> 1) & 1) - ((part >> 2) & 1) - (part >> 3)
               >= 4 - (best & 1) - ((best >> 1) & 1) - ((best >> 2) & 1) - (best >> 3))
            continue;
         for (k = 0; k < i.n_src && sm2_swizzled(c, &i, k, part); k++)
            ;
         if (k == i.n_src)
            best = part;
      }
      if (!best || best == i.lanes)
      {
         SM3_FAIL(c);
         return;
      }
      {
         sm3_ins one = i;
         one.lanes = (uint8_t)best;
         sm2_put(c, m, one);
         i.lanes &= (uint8_t)~best;
         sm2_put(c, m, i);
      }
      return;
   }
   for (k = 0; k < i.n_src; k++)
      if (!sm2_swizzled(c, &i, k, i.lanes))
         sm2_aside(c, m, &i, k, S_MOV);
   for (guard = 0; guard < 8; guard++)
   {
      /* constants: one register, read twice at most */
      for (k = 0, consts = 0, regs = 0, creg = 0xffffffffu; k < i.n_src; k++)
         if (sm2_is_ahead(&i.s[k]))
         {
            const unsigned reg = i.s[k].kind == K_IMM ? 0xfffeu : i.s[k].reg;
            consts++;
            regs += creg != 0xffffffffu && creg != reg;
            creg = reg;
         }
      if (consts > 2)
      {
         for (k = 0; !sm2_is_ahead(&i.s[k]); k++)
            ;
         sm2_aside(c, m, &i, k, S_MOV);
         continue;
      }
      if (regs)
      {
         if (c->pixel && sm2_fused(c, &i))
            continue;
         /* (an immediate rather: more read them) */
         for (j = i.n_src, k = 0; k < i.n_src; k++)
            if (sm2_is_ahead(&i.s[k]) && (j == i.n_src || i.s[k].kind == K_IMM))
               j = k;
         sm2_aside(c, m, &i, j, S_MOV);
         continue;
      }
      if (sm2_pooled(c, &i))
      {
         for (k = 0; i.s[k].kind != K_IMM; k++)
            ;
         sm2_aside(c, m, &i, k, S_MOV);
         continue;
      }
      break;
   }
   for (k = 0, vreg = 0xffffffffu; k < i.n_src; k++)
      if (i.s[k].kind == K_INPUT)
      {
         if (vreg != 0xffffffffu && vreg != i.s[k].reg)
            sm2_aside(c, m, &i, k, S_MOV);
         else
            vreg = i.s[k].reg;
      }
   sm2_emit(c, m, &i);
}

static void sm2_aside(sm3_ctx *c, sm2_reach *m, sm3_ins *i, unsigned k, unsigned op)
{
   const unsigned lanes = lanes_read(i, k);
   sm3_src was = i->s[k], r;
   sm3_ins alone;
   unsigned j, b;
   was.neg = was.abs = 0;
   for (b = 0; b < m->near_.window && b < m->near_.count; b++)
   {
      const sm3_ins *had = &m->near_.ins[(m->near_.count - 1 - b) % SM3_NEAR];
      if (had->op != op || had->s[0].kind != was.kind || (was.kind != K_IMM && had->s[0].reg != was.reg)
            || (lanes & ~(unsigned)had->lanes))
         continue;
      for (j = 0; j < 4 && (!(lanes & (1u << j)) || (was.kind == K_IMM ? had->s[0].imm[j] == was.imm[j]
                     : had->s[0].swz[j] == was.swz[j])); j++)
         ;
      if (j == 4)
         break;
   }
   memset(&alone, 0, sizeof(alone));
   if (b < m->near_.window && b < m->near_.count)
      alone = m->near_.ins[(m->near_.count - 1 - b) % SM3_NEAR];
   else
   {
      alone.op    = (uint8_t)op;
      alone.n_src = 1;
      alone.lanes = (uint8_t)lanes;
      alone.dst   = (uint16_t)new_vreg(c, 4);
      alone.s[0]  = was;
      m->near_.ins[m->near_.count++ % SM3_NEAR] = alone;
      sm2_put(c, m, alone);
   }
   r     = in_register(K_VREG, alone.dst, i->s[k].n);
   r.neg = i->s[k].neg;
   i->s[k] = r;
}

static void sm2_put_in_reach(sm3_ctx *c, unsigned near_)
{
   sm2_reach m;
   unsigned  n = c->n_ins, start = SM3_MAX_INS - n, at;
   if (n * 2 > SM3_MAX_INS)
   {
      SM3_FAIL(c);
      return;
   }
   m.near_.count  = 0;
   m.near_.window = near_;
   m.to = 0;
   memmove(&c->ins[start], &c->ins[0], n * sizeof(c->ins[0]));
   for (at = start; at < SM3_MAX_INS && !c->failed; at++)
   {
      m.from = at + 1;
      if (c->ins[at].op != S_DEAD)
         sm2_put(c, &m, c->ins[at]);
   }
   c->n_ins = m.to;
}

/* What has to be where it is said: whole registers a texture is read to
 * or by, and where the swizzles are few every value of more than a lane */
static void sm2_places(sm3_ctx *c)
{
   unsigned at, k;
   for (at = 0; at < c->n_ins; at++)
   {
      const sm3_ins *i = &c->ins[at];
      if (sm2_samples(i->op) || i->op == S_SINCOS)
      {
         c->vreg[i->dst].live  = 15;
         c->vreg[i->dst].fixed = 1;
      }
      for (k = 0; k < i->n_src; k++)
         if (i->s[k].kind == K_VREG && (sm2_whole(i) || i->out) && c->vreg[i->s[k].reg].fixed != 2)
            c->vreg[i->s[k].reg].fixed = sm2_whole(i) ? 2 : 1;
   }
   for (k = 1; c->tidy && k < c->n_vregs; k++)
      if (!c->vreg[k].fixed && c->vreg[k].live & (c->vreg[k].live - 1u))
         c->vreg[k].fixed = 1;
}

/* the registers of a pixel shader's constants: those read, side by side */
static void sm2_give_constants(sm3_ctx *c)
{
   unsigned at, k, j;
   sm3_info *info = c->info;
   for (at = 0; at < c->n_ins; at++)
      for (k = 0; k < c->ins[at].n_src; k++)
      {
         sm3_src *s = &c->ins[at].s[k];
         if (s->kind != K_CONST)
            continue;
         for (j = 0; j < info->constants && info->constant[j] != s->reg; j++)
            ;
         if (j == SM2_CONSTS)
         {
            SM3_FAIL(c);
            return;
         }
         if (j == info->constants)
            info->constant[info->constants++] = s->reg;
      }
}

static unsigned sm2_constant(const sm3_ctx *c, unsigned reg)
{
   unsigned j;
   for (j = 0; j < c->info->constants && c->info->constant[j] != reg; j++)
      ;
   return j;
}

/* only what is read of what is worked out ahead stays */
static void sm2_drop_ahead(sm3_ctx *c)
{
   uint8_t  used[SM3_HOST_OPS];
   uint16_t now[SM3_HOST_OPS];
   unsigned i, k, n = 0;
   memset(used, 0, sizeof(used));
   memset(now, 0, sizeof(now));
   for (i = 0; i < c->info->constants; i++)
      if (c->info->constant[i] >= SM3_HOST)
         used[c->info->constant[i] - SM3_HOST] = 1;
   for (i = c->host.count; i-- > 0; )
      if (used[i])
         for (k = 0; k < 4; k++)
         {
            const unsigned reg = c->host.op[i].reg[k];
            if (reg != SM3_HOST_IMM && reg >= SM3_HOST)
               used[reg - SM3_HOST] = 1;
         }
   for (i = 0; i < c->host.count; i++)
   {
      if (!used[i])
         continue;
      now[i] = (uint16_t)(SM3_HOST + n);
      c->host.op[n] = c->host.op[i];
      for (k = 0; k < 4; k++)
         if (c->host.op[n].reg[k] != SM3_HOST_IMM)
         {
            if (c->host.op[n].reg[k] >= SM3_HOST)
               c->host.op[n].reg[k] = now[c->host.op[n].reg[k] - SM3_HOST];
            else
               c->info->reads[c->host.op[n].reg[k]] = 15;
         }
      n++;
   }
   c->host.count = n;
   for (i = 0; i < c->n_ins; i++)
      for (k = 0; k < c->ins[i].n_src; k++)
         if (c->ins[i].s[k].kind == K_CONST && c->ins[i].s[k].reg >= SM3_HOST)
            c->ins[i].s[k].reg = now[c->ins[i].s[k].reg - SM3_HOST];
   for (i = 0; i < c->info->constants; i++)
      if (c->info->constant[i] >= SM3_HOST)
         c->info->constant[i] = now[c->info->constant[i] - SM3_HOST];
}

/* ---- both models ---- */

/* A move of what nothing reads after it, to a place it need not leave:
 * its lanes stay where they are and the rest of the result comes beside */
static int stay(sm3_ctx *c, const sm3_ins *i, sm3_vreg *v, uint8_t *used)
{
   const sm3_vreg *from;
   unsigned j, k, taken;
   if (i->op != S_MOV || i->s[0].kind != K_VREG || v->fixed)
      return 0;
   from  = &c->vreg[i->s[0].reg];
   if (from->given != 2)
      return 0;
   taken = used[from->reg];
   for (j = 0; j < 4; j++)
      if (i->lanes & (1u << j))
      {
         unsigned at = from->map[i->s[0].swz[j]];
         if (taken & (1u << at))
            return 0;
         taken |= 1u << at;
         v->map[j] = (uint8_t)at;
      }
   for (j = 0; j < 4; j++)
      if (v->live & ~(unsigned)i->lanes & (1u << j))
      {
         for (k = 0; k < 4 && (taken & (1u << k)); k++)
            ;
         if (k == 4)
            return 0;
         taken |= 1u << k;
         v->map[j] = (uint8_t)k;
      }
   v->reg   = from->reg;
   v->given = 1;
   used[from->reg] = (uint8_t)taken;
   return 1;
}

/* the components a value has are free again */
static void take_back(sm3_vreg *v, uint8_t *used)
{
   unsigned j;
   if (v->given != 1)
      return;
   for (j = 0; j < 4; j++)
      if (v->live & (1u << j))
         used[v->reg] &= (uint8_t)~(1u << v->map[j]);
   v->given = 2;
}

/* How deep the texture reads hang on each other, by register: a read whose
 * coordinates come from a register, or whose result goes to one written
 * before, is one deeper than what that register is from. (So the runtime
 * has it, a kill too; three deep is the most there is.) */
typedef struct sm2_orders
{
   uint8_t of[SM3_TEMPS];
   uint8_t written[SM3_TEMPS];
} sm2_orders;

static void sm2_order(sm3_ctx *c, sm2_orders *o, const sm3_ins *i, unsigned to)
{
   unsigned k, most = 0, from = 0;
   for (k = 0; k < i->n_src; k++)
      if (i->s[k].kind == K_VREG)
      {
         const unsigned r = c->vreg[i->s[k].reg].reg;
         most = o->of[r] > most ? o->of[r] : most;
         from = 1;
      }
   if (sm2_whole(i))
   {
      if (i->op != S_KILL && o->written[to])
      {
         most = o->of[to] > most ? o->of[to] : most;
         from = 1;
      }
      most += from;
      if (most > c->info->order)
         c->info->order = most;
      if (i->op == S_KILL)
         to = c->vreg[i->s[0].reg].reg; /* (it counts as written by it) */
      o->of[to] = (uint8_t)(most > 250 ? 250 : most);
   }
   else if (i->out)
      return;
   else
      o->of[to] = (uint8_t)(o->of[to] > most ? o->of[to] : most);
   o->written[to] = 1;
}

static void give_registers(sm3_ctx *c)
{
   static const uint8_t room[16] = { 4, 3, 3, 2, 3, 2, 2, 1, 3, 2, 2, 1, 2, 1, 1, 0 };
   uint8_t  used[SM3_TEMPS];
   sm2_orders orders;
   const unsigned temps = c->two ? c->two->temps : SM3_TEMPS;
   unsigned at, k, j, r, unread = 0;
   memset(used, 0, sizeof(used));
   memset(&orders, 0, sizeof(orders));
   for (k = 0; k < c->n_vregs; k++)
   {
      c->vreg[k].first = 0xffffffffu;
      c->vreg[k].last  = 0;
      c->vreg[k].given = 0;
   }
   for (at = 0; at < c->n_ins; at++)
   {
      const sm3_ins *i = &c->ins[at];
      for (k = 0; k < i->n_src; k++)
         if (i->s[k].kind == K_VREG)
            c->vreg[i->s[k].reg].last = at;
      if (!i->out && i->op != S_KILL && c->vreg[i->dst].first > at)
         c->vreg[i->dst].first = at;
   }
   for (at = 0; at < c->n_ins; at++)
   {
      const sm3_ins *i = &c->ins[at];
      sm3_vreg *v;
      unsigned need, best = SM3_TEMPS, best_free = 999;
      /* what was read for the last time is free for the result */
      for (k = 0; k < i->n_src; k++)
         if (i->s[k].kind == K_VREG && c->vreg[i->s[k].reg].last == at)
            take_back(&c->vreg[i->s[k].reg], used);
      /* (and what the one before wrote that nothing after it reads) */
      if (unread)
         take_back(&c->vreg[unread], used);
      unread = 0;
      if (i->out || i->op == S_KILL)
      {
         if (c->two)
            sm2_order(c, &orders, i, 0);
         continue;
      }
      v = &c->vreg[i->dst];
      if (v->given)
      {
         if (c->two)
            sm2_order(c, &orders, i, v->reg);
         continue;
      }
      if (v->last <= at)
         unread = i->dst;
      need = 4u - room[v->live & 15];
      if (stay(c, i, v, used))
      {
         if (c->two)
            sm2_order(c, &orders, i, v->reg);
         continue;
      }
      /* the fullest register it fits */
      for (r = 0; r < temps; r++)
      {
         unsigned free_ = room[used[r] & 15];
         if (v->fixed ? (used[r] & v->live) != 0 : free_ < need)
            continue;
         /* (a sine is not written to the register it is of) */
         if (i->op == S_SINCOS && i->s[0].kind == K_VREG && c->vreg[i->s[0].reg].reg == r)
            continue;
         /* (nor a power to that of its exponent) */
         if (i->op == S_POW && i->s[1].kind == K_VREG && c->vreg[i->s[1].reg].reg == r)
            continue;
         /* (what is written over makes a texture read hang on it) */
         if (c->two && sm2_samples(i->op))
            free_ = !orders.written[r] ? 0 : 1u + orders.of[r];
         else if (c->two && c->vreg[i->dst].fixed == 2)
            free_ += 8u * orders.of[r];
         if (free_ < best_free)
         {
            best = r;
            best_free = free_;
         }
      }
      if (best >= temps)
      {
         SM3_FAIL(c);
         return;
      }
      v->reg   = (uint8_t)best;
      v->given = 1;
      for (j = 0, k = 0; j < 4; j++)
      {
         if (!(v->live & (1u << j)))
            continue;
         if (v->fixed)
            k = j;
         while (used[best] & (1u << k))
            k++;
         v->map[j] = (uint8_t)k;
         used[best] |= (uint8_t)(1u << k);
      }
      if (best + 1 > c->info->temps)
         c->info->temps = best + 1;
      if (c->two)
         sm2_order(c, &orders, i, best);
   }
}

/* ---- tokens ---- */

static void token(sm3_ctx *c, uint32_t t)
{
   dx_blob *o = c->out;
   if (dx_blob_reserve(o, o->size + 4))
   {
      SM3_FAIL(c);
      return;
   }
   o->data[o->size++] = (uint8_t)t;
   o->data[o->size++] = (uint8_t)(t >> 8);
   o->data[o->size++] = (uint8_t)(t >> 16);
   o->data[o->size++] = (uint8_t)(t >> 24);
}

static uint32_t reg_bits(unsigned type, unsigned reg)
{
   return 0x80000000u | (type & 7u) << 28 | (type >> 3) << 11 | reg;
}

static void dst_token(sm3_ctx *c, unsigned type, unsigned reg, unsigned mask, int sat)
{
   token(c, reg_bits(type, reg) | (uint32_t)mask << 16 | (sat ? 1u << 20 : 0u));
}

static void declare(sm3_ctx *c, uint32_t usage, unsigned type, unsigned reg, unsigned mask)
{
   token(c, S_DCL | 2u << 24);
   token(c, 0x80000000u | usage);
   dst_token(c, type, reg, mask, 0);
}

/* An operand as shader model 2 is given it: a pixel shader's constant by
 * its place among those read, and a swizzle of those there are */
static void sm2_source(sm3_ctx *c, const sm3_ins *i, unsigned k, unsigned mask, unsigned *reg, uint32_t *swz)
{
   unsigned j;
   if (i->s[k].kind == K_CONST && c->pixel)
      *reg = sm2_constant(c, i->s[k].reg);
   if (sm2_whole(i) || (i->op == S_SINCOS && k) || (i->out == 1 + T_COLOROUT))
      *swz = 0xe4u << 16;
   else if (c->tidy)
   {
      const unsigned need = i->op == S_DP3 ? 7u : i->op == S_DP4 ? 15u : i->op == S_DP2ADD ? (k < 2 ? 3u : 15u)
         : i->op == S_SINCOS || (c->pixel && i->out) || !sm2_by_lane(i->op) ? 15u : mask;
      const uint8_t *legal;
      uint8_t at[4];
      for (j = 0; j < 4; j++)
         at[j] = (uint8_t)((*swz >> (16 + 2 * j)) & 3);
      if (!(legal = sm2_swizzle(at, need)))
      {
         SM3_FAIL(c);
         return;
      }
      for (*swz = 0, j = 0; j < 4; j++)
         *swz |= (uint32_t)legal[j] << (16 + 2 * j);
   }
}

static void write_instruction(sm3_ctx *c, const sm3_ins *i)
{
   static const uint8_t types[] = { 0, T_TEMP, T_INPUT, T_CONST, 0, T_MISC };
   const int texture = i->op == S_TEX || i->op == S_TEXLDL || i->op == S_TEXLDD || i->op == S_TEXLDB;
   const sm3_vreg *v = i->out ? NULL : &c->vreg[i->dst];
   unsigned mask = 0, j, k, by_mask, count;
   uint8_t  where[4];

   for (j = 0; j < 4; j++)
   {
      where[j] = (uint8_t)(v ? v->map[j] : j);
      if (i->lanes & (1u << j))
         mask |= 1u << where[j];
   }
   if (i->op == S_MOV && v && i->s[0].kind == K_VREG && !i->sat && !i->s[0].neg && !i->s[0].abs
       && c->vreg[i->s[0].reg].reg == v->reg)
   {
      /* (to where it is) */
      for (j = 0; j < 4 && (!(i->lanes & (1u << j)) || c->vreg[i->s[0].reg].map[i->s[0].swz[j]] == where[j]); j++)
         ;
      if (j == 4)
         return;
   }
   if (i->op == S_KILL)
   {
      token(c, S_KILL | 1u << 24);
      dst_token(c, T_TEMP, c->vreg[i->s[0].reg].reg, 0xf, 0);
      c->info->textures++;
      return;
   }
   by_mask = i->op != S_DP3 && i->op != S_DP4 && i->op != S_DP2ADD && !texture && i->op != S_SINCOS;
   count   = 1u + i->n_src + (unsigned)texture;
   if (c->two && texture)
      mask = 0xf;
   token(c, (i->op == S_TEXLDB ? S_TEX | 2u << 16 : (uint32_t)i->op) | count << 24);
   dst_token(c, i->out ? i->out - 1u : (unsigned)T_TEMP, i->out ? i->dst : v->reg, mask, i->sat);
   for (k = 0; k < i->n_src; k++)
   {
      const sm3_src *s = &i->s[k];
      unsigned read = lanes_read(i, k), first = 0, reg = s->reg;
      uint32_t swz = 0;
      uint8_t  at[4];
      while (!(read & (1u << first)))
         first++;
      for (j = 0; j < 4; j++)
      {
         unsigned l = (read & (1u << j)) ? j : first;
         at[j] = s->kind == K_VREG ? c->vreg[s->reg].map[s->swz[l]] : s->swz[l];
      }
      if (s->kind == K_VREG)
         reg = c->vreg[s->reg].reg;
      else if (s->kind == K_CONST && s->reg < 256)
         c->info->reads[s->reg] |= (uint8_t)comps_read(i, k);
      /* a lane is read where the result's is written */
      for (j = 0; j < 4; j++)
      {
         unsigned from = j, l;
         if (by_mask)
         {
            for (from = first, l = 0; l < 4; l++)
               if ((i->lanes & (1u << l)) && where[l] == j)
                  from = l;
         }
         swz |= (uint32_t)at[from] << (16 + 2 * j);
      }
      if (c->two)
         sm2_source(c, i, k, mask, &reg, &swz);
      token(c, reg_bits(c->two && c->pixel && s->kind == K_INPUT ? (unsigned)T_TEXTURE : types[s->kind], reg) | swz | (s->abs ? (s->neg ? 12u : 11u) : (s->neg ? 1u : 0u)) << 24);
      if (k == 0 && texture)
      {
         token(c, reg_bits(T_SAMPLER, i->sampler) | 0xe4u << 16);
         c->info->samplers |= (uint16_t)(1u << i->sampler);
      }
   }
   switch (i->op)
   {
      case S_TEX:    c->info->textures++; c->info->slots += !c->two; break;
      case S_TEXLDB: c->info->textures++; break;
      case S_TEXLDD: c->info->textures++; c->info->slots += 2; break;
      case S_POW:    c->info->slots += 3; break;
      case S_SINCOS: c->info->slots += 8; break;
      case S_TEXLDL: case S_DSX: case S_DSY: case S_DP2ADD: c->info->slots += 2; break;
      default:       c->info->slots++; break;
   }
}

static void write_shader(sm3_ctx *c)
{
   unsigned k, j;
   uint16_t samplers = 0;

   token(c, (c->pixel ? 0xffff0000u : 0xfffe0000u) | (!c->two ? 0x300u : c->two->x ? 0x201u : 0x200u));
   for (k = 0; k < c->n_pool; k++)
   {
      const unsigned at = c->two && c->pixel ? sm2_constant(c, c->o->c_free + k) : c->o->c_free + k;
      if (c->two && c->pixel && at == c->info->constants)
         continue;
      token(c, S_DEF | 5u << 24);
      dst_token(c, T_CONST, at, 0xf, 0);
      for (j = 0; j < 4; j++)
      {
         uint32_t u;
         memcpy(&u, &c->pool[k][j], 4);
         token(c, u);
      }
   }
   for (k = 0; k < c->n_ins; k++)
   {
      const sm3_ins *i = &c->ins[k];
      if (i->op == S_TEX || i->op == S_TEXLDL || i->op == S_TEXLDD || i->op == S_TEXLDB)
         samplers |= (uint16_t)(1u << i->sampler);
      for (j = 0; j < i->n_src; j++)
         if (i->s[j].kind == K_INPUT)
            c->in_read[i->s[j].reg & 15] = 1;
         else if (i->s[j].kind == K_POS)
            c->pos_read = 1;
   }
   if (c->pixel)
   {
      for (k = 0; k < 16; k++)
         if (c->in_read[k] && c->two)
            declare(c, 0, T_TEXTURE, k, k == SM2_AUX ? 0xfu : lanes_of(c->in_comps[k]));
         else if (c->in_read[k])
            declare(c, 5u | k << 16, T_INPUT, k, k == SM3_AUX ? 7u : lanes_of(c->in_comps[k]));
      if (c->pos_read)
         declare(c, 0, T_MISC, 0, 3);
      for (k = 0; k < 16; k++)
         if (samplers & (1u << k))
         {
            token(c, S_DCL | 2u << 24);
            token(c, 0x80000000u | 2u << 27);
            dst_token(c, T_SAMPLER, k, 0xf, 0);
         }
   }
   else
   {
      for (k = 0; k < c->p.n_vars; k++)
         if (storage(c, c->p.vars[k]) == SPVP_SC_INPUT)
         {
            unsigned loc = c->p.deco[c->p.vars[k]].location;
            declare(c, 5u | (uint32_t)loc << 16, T_INPUT, loc, 0xf);
         }
      if (!c->two)
         declare(c, 0, T_OUTPUT, 0, 0xf);
      for (k = 0; k <= SM3_AUX && !c->two; k++)
         if (c->in_comps[k])
            declare(c, 5u | k << 16, T_OUTPUT, 1 + k, lanes_of(c->in_comps[k]));
   }
   for (k = 0; k < c->n_ins; k++)
      write_instruction(c, &c->ins[k]);
   token(c, 0xffffu);
   /* (those are the shader's own) */
   for (k = 0; k < c->info->constants; k++)
      if (c->info->constant[k] >= c->o->c_free && c->info->constant[k] < SM3_HOST)
         c->info->constant[k] = 0xffff;
}

const sm3_host *sm3_host_of(const void *scratch) { return &((const sm3_ctx*)scratch)->host; }

int sm3_from_spirv(void *scratch, const uint32_t *spv, unsigned words,
      const sm3_options *o, dx_blob *out, sm3_info *info)
{
   sm3_ctx *c = (sm3_ctx*)scratch;
   uint32_t id;

   memset(c, 0, offsetof(sm3_ctx, p));
   memset(&c->vreg[0], 0, sizeof(c->vreg[0]));
   memset(info, 0, sizeof(*info));
   c->o    = o;
   c->two  = o->two;
   c->tidy = 0;
   c->host.count = 0;
   c->info = info;
   c->out  = out;
   c->n_vregs = 1;
   out->size  = 0;
   if (spvp_parse(&c->p, spv, words) || (c->p.stage != 0 && c->p.stage != 4))
      SM3_REFUSE;
   memset(c->val, 0, c->p.bound * sizeof(c->val[0]));
   memset(c->image, 0, c->p.bound * sizeof(c->image[0]));
   memset(c->bits, 0, c->p.bound * sizeof(c->bits[0]));
   memset(c->ptr, 0, c->p.bound * sizeof(c->ptr[0]));
   memset(c->slot, 0, c->p.bound * sizeof(c->slot[0]));
   c->pixel = c->p.stage == 4;
   if (c->two)
   {
      c->tidy = c->pixel && !c->two->swizzles;
      c->lo[0] = -SM2_FAR;
      c->hi[0] = SM2_FAR;
      if (c->pixel && o->clip)
         SM3_REFUSE;
   }
   info->linear = o->linear;
   for (id = 0; !c->pixel && id < c->p.n_vars; id++)
   {
      uint32_t v = c->p.vars[id];
      if (c->p.ids[v].a == SPVP_SC_OUTPUT && (c->p.ids[v].flags & SPVP_F_NOPERSPECTIVE)
          && (c->p.ids[v].flags & SPVP_F_HAS_LOCATION) && c->p.deco[v].location < SM3_AUX)
         info->linear |= (uint16_t)(1u << c->p.deco[v].location);
   }

   for (id = 1; id < c->p.bound; id++)
   {
      const spvp_id *v = &c->p.ids[id];
      uint32_t pointee;
      unsigned count = 1;
      if (v->kind != SPVP_VARIABLE || (v->a != SPVP_SC_FUNCTION && v->a != SPVP_SC_OUTPUT))
         continue;
      pointee = c->p.ids[v->type].a;
      if (c->p.ids[pointee].kind == SPVP_TYPE_ARRAY)
         count = c->p.ids[pointee].b;
      if (c->n_slots + count > SM3_MAX_SLOTS)
         SM3_REFUSE;
      c->slot[id]  = (uint16_t)(1 + c->n_slots);
      c->n_slots  += count;
   }

   translate(c);
   if (c->failed)
      return -1;
   drop_unread(c);
   if (c->two && c->pixel)
   {
      sm2_settle(c);
      clamp_where_made(c);
      sm2_settle(c);
      sm2_pair(c);
   }
   else
      clamp_where_made(c);
   if (c->two)
      sm2_put_in_reach(c, o->thrifty ? 0 : SM3_NEAR);
   else
      put_in_reach(c, o->thrifty ? 0 : SM3_NEAR);
   if (c->failed)
      return -1;
   drop_unread(c);
   if (c->two)
   {
      sm2_places(c);
      if (c->pixel)
      {
         sm2_give_constants(c);
         sm2_drop_ahead(c);
      }
      if (c->failed)
         return -1;
   }
   give_registers(c);
   if (c->failed)
   {
      /* once more, with nothing held in a register for a later use */
      sm3_options again = *o;
      if (o->thrifty)
         return -1;
      again.thrifty = 1;
      return sm3_from_spirv(scratch, spv, words, &again, out, info);
   }
   write_shader(c);
   if (c->two && (info->slots > c->two->slots || info->textures > c->two->textures || info->order > c->two->order))
      SM3_FAIL(c);
   return c->failed ? -1 : 0;
}
