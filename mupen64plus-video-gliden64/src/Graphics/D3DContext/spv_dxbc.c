/* vk_spirv.c's SPIR-V as D3D11 shader model 5.0 bytecode (DXBC). C89.
 *
 * SPIR-V's values become temporary registers, the views of other values
 * (an extract, a shuffle, a spread) only another swizzle of theirs, and a
 * register is used again once the last instruction reading it has run:
 * the code is straight but for structured selections, so that order is
 * the order things happen in. Locals keep their registers; local arrays
 * are indexable temporaries; outputs are written to registers of their
 * own and copied out at the end, as DXBC cannot read an output back. */

#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#include "dx_shader.h"
#include "spv_parse.h"

#define DXB_MAX_TOKENS 65536
#define DXB_MAX_TEMPS  4096
#define DXB_MAX_DEPTH  64

/* opcodes */
enum
{
   D_ADD = 0, D_AND = 1, D_DERIV_RTX = 11, D_DERIV_RTY = 12, D_DISCARD = 13, D_DIV = 14,
   D_DP2 = 15, D_DP3 = 16, D_DP4 = 17, D_ELSE = 18, D_ENDIF = 21, D_EQ = 24, D_EXP = 25,
   D_FRC = 26, D_FTOI = 27, D_GE = 29, D_IADD = 30, D_IF = 31, D_IEQ = 32, D_IGE = 33,
   D_ILT = 34, D_IMAX = 36, D_IMUL = 38, D_INE = 39, D_INEG = 40, D_ISHR = 42, D_ITOF = 43,
   D_LD = 45, D_LD_MS = 46, D_LOG = 47, D_LT = 49, D_MAD = 50, D_MIN = 51, D_MAX = 52,
   D_MOV = 54, D_MOVC = 55, D_MUL = 56, D_NE = 57, D_NOT = 59, D_OR = 60, D_RESINFO = 61,
   D_RET = 62, D_ROUND_NI = 65, D_SAMPLE = 69, D_SAMPLE_L = 72, D_SINCOS = 77, D_UDIV = 78,
   D_XOR = 87,
   D_DCL_RESOURCE = 88, D_DCL_CB = 89, D_DCL_SAMPLER = 90, D_DCL_INPUT = 95, D_DCL_INPUT_PS = 98,
   D_DCL_INPUT_PS_SIV = 100, D_DCL_OUTPUT = 101, D_DCL_OUTPUT_SIV = 103, D_DCL_TEMPS = 104,
   D_DCL_INDEXABLE_TEMP = 105, D_DCL_GLOBAL_FLAGS = 106, D_DCL_UAV_TYPED = 156,
   D_LD_UAV_TYPED = 163, D_STORE_UAV_TYPED = 164
};

/* operand types */
enum
{
   R_TEMP = 0, R_INPUT = 1, R_OUTPUT = 2, R_INDEXABLE = 3, R_IMM32 = 4, R_SAMPLER = 6,
   R_RESOURCE = 7, R_CB = 8, R_DEPTH = 12, R_NULL = 13, R_UAV = 30
};

/* where a value lives */
enum { V_NONE = 0, V_TEMP, V_INPUT, V_IMM, V_CB, V_IMAGE };

typedef struct dxb_val
{
   uint8_t  file;
   uint8_t  n;
   uint8_t  swz[4];
   uint8_t  cb;        /* V_CB: the b register; V_IMAGE: the binding */
   uint8_t  rel_comp;  /* V_CB with a relative index: the index's component */
   uint16_t reg;       /* register, or the cb's vec4 */
   uint16_t rel_reg;   /* V_CB relative: the temp holding the index; 0xffff none */
   uint32_t imm[4];
} dxb_val;

/* what an access chain points at */
typedef struct dxb_ptr
{
   uint32_t var;
   uint32_t idx[2];
   uint8_t  count;
} dxb_ptr;

typedef struct dxb_if
{
   uint32_t else_label;
   uint32_t merge_label;
} dxb_if;

typedef struct dxb_ctx
{
   uint8_t         busy[DXB_MAX_TEMPS];
   unsigned        temps;                     /* high water */
   unsigned        indexables;
   uint16_t        idx_len[32];
   unsigned        n_code;
   unsigned        n_decl;
   dxb_if          ifs[DXB_MAX_DEPTH];
   unsigned        n_ifs;
   unsigned        index;                     /* the instruction being translated */
   int             dead;                      /* after a kill: the block nothing reaches */
   int             returned;
   int             overflow;
   const dx_bindings *b;
   /* what the shader uses */
   uint32_t        srv_used;                  /* bindings */
   uint32_t        srv_uint;
   uint32_t        srv_ms;
   uint32_t        sampler_used;
   uint32_t        uav_used;
   uint32_t        cb_used;                   /* b registers */
   uint32_t        cb_dynamic;
   uint16_t        cb_size[32];
   int             uses_flip;
   int             refused_at;     /* the line that refused, for the tests */
   /* what is above is zeroed, and by what the module has of them the
    * arrays by id; the rest is written before it is read */
   spvp_module     p;
   dxb_val         val[SPVP_MAX_IDS];
   dxb_ptr         ptr[SPVP_MAX_IDS];
   uint16_t        var_reg[SPVP_MAX_IDS];     /* locals, outputs: their temp; arrays: their x# */
   uint32_t        release[DXB_MAX_TEMPS];    /* last instruction reading the temp, of a busy one */
   uint32_t        code[DXB_MAX_TOKENS];
   uint32_t        decl[4096];
} dxb_ctx;

size_t dxbc_scratch_size(void) { return sizeof(dxb_ctx); }

int dxbc_refused_at(const void *scratch)
{
   const dxb_ctx *c = (const dxb_ctx*)scratch;
   return c->refused_at ? c->refused_at : -c->p.refused_at;
}

#define DXB_MARK(c) do { if (!(c)->refused_at) (c)->refused_at = __LINE__; } while (0)
#define DXB_REFUSE do { DXB_MARK(c); return -1; } while (0)
#define DXB_FAIL(c) do { (c)->overflow = 1; DXB_MARK(c); } while (0)

/* ---- tokens ---- */

static void tok(dxb_ctx *c, uint32_t t)
{
   if (c->n_code >= DXB_MAX_TOKENS)
   {
      DXB_FAIL(c);
      return;
   }
   c->code[c->n_code++] = t;
}

static void dtok(dxb_ctx *c, uint32_t t)
{
   if (c->n_decl >= sizeof(c->decl) / sizeof(c->decl[0]))
   {
      DXB_FAIL(c);
      return;
   }
   c->decl[c->n_decl++] = t;
}

static unsigned begin(dxb_ctx *c, uint32_t op)
{
   unsigned at = c->n_code;
   tok(c, op);
   return at;
}

static void end(dxb_ctx *c, unsigned at)
{
   if (at < DXB_MAX_TOKENS)
      c->code[at] |= (uint32_t)(c->n_code - at) << 24;
}

static uint32_t swz_bits(const uint8_t *s)
{
   return (uint32_t)s[0] | (uint32_t)s[1] << 2 | (uint32_t)s[2] << 4 | (uint32_t)s[3] << 6;
}

#define MOD_NEG 1u
#define MOD_ABS 2u

/* a source: lanes 0..n-1 of the instruction read v's components; a scalar
 * is read in every lane */
static void src(dxb_ctx *c, const dxb_val *v, unsigned mod)
{
   uint8_t s[4];
   unsigned k;
   uint32_t ext = mod ? (1u << 31) : 0u;
   for (k = 0; k < 4; k++)
      s[k] = v->swz[k < v->n ? k : (unsigned)(v->n - 1)];
   switch (v->file)
   {
      case V_IMM:
      {
         uint32_t vals[4];
         for (k = 0; k < 4; k++)
            vals[k] = v->imm[k < v->n ? k : (unsigned)(v->n - 1)];
         if (mod & MOD_ABS)
            for (k = 0; k < 4; k++)
               vals[k] &= 0x7fffffffu;
         if (mod & MOD_NEG)
            for (k = 0; k < 4; k++)
               vals[k] ^= 0x80000000u;
         tok(c, 2u | (uint32_t)R_IMM32 << 12);
         for (k = 0; k < 4; k++)
            tok(c, vals[k]);
         return;
      }
      case V_TEMP:
         tok(c, ext | 2u | 1u << 2 | swz_bits(s) << 4 | (uint32_t)R_TEMP << 12 | 1u << 20);
         if (mod)
            tok(c, 1u | (mod & 3u) << 6);
         tok(c, v->reg);
         return;
      case V_INPUT:
         tok(c, ext | 2u | 1u << 2 | swz_bits(s) << 4 | (uint32_t)R_INPUT << 12 | 1u << 20);
         if (mod)
            tok(c, 1u | (mod & 3u) << 6);
         tok(c, v->reg);
         return;
      case V_CB:
         if (v->rel_reg != 0xffffu)
         {
            /* cb#[vec4 + r.c] */
            tok(c, ext | 2u | 1u << 2 | swz_bits(s) << 4 | (uint32_t)R_CB << 12 | 2u << 20 | 3u << 25);
            if (mod)
               tok(c, 1u | (mod & 3u) << 6);
            tok(c, v->cb);
            tok(c, v->reg);
            tok(c, 2u | 2u << 2 | (uint32_t)v->rel_comp << 4 | (uint32_t)R_TEMP << 12 | 1u << 20);
            tok(c, v->rel_reg);
            return;
         }
         tok(c, ext | 2u | 1u << 2 | swz_bits(s) << 4 | (uint32_t)R_CB << 12 | 2u << 20);
         if (mod)
            tok(c, 1u | (mod & 3u) << 6);
         tok(c, v->cb);
         tok(c, v->reg);
         return;
      default:
         DXB_FAIL(c);
         return;
   }
}

static void dst_temp(dxb_ctx *c, unsigned reg, unsigned mask)
{
   tok(c, 2u | (uint32_t)mask << 4 | (uint32_t)R_TEMP << 12 | 1u << 20);
   tok(c, reg);
}

static void dst_null(dxb_ctx *c)
{
   tok(c, (uint32_t)R_NULL << 12);
}

static unsigned mask_of(unsigned n) { return (1u << n) - 1u; }

/* ---- registers ---- */

static void free_dead(dxb_ctx *c)
{
   unsigned r;
   for (r = 0; r < c->temps; r++)
      if (c->busy[r] == 1 && c->release[r] < c->index)
         c->busy[r] = 0;
}

/* busy: 1 held by values, 2 held for the whole shader */
static unsigned new_temp(dxb_ctx *c, uint32_t release, int forever)
{
   unsigned r;
   for (r = 0; r < c->temps; r++)
      if (!c->busy[r])
         break;
   if (r == c->temps)
   {
      if (c->temps >= DXB_MAX_TEMPS)
      {
         DXB_FAIL(c);
         return 0;
      }
      c->temps++;
   }
   c->busy[r]    = forever ? 2 : 1;
   c->release[r] = release;
   return r;
}

static void hold(dxb_ctx *c, const dxb_val *v, uint32_t until)
{
   if (v->file == V_TEMP && v->reg < DXB_MAX_TEMPS && c->busy[v->reg] == 1 && c->release[v->reg] < until)
      c->release[v->reg] = until;
   if (v->file == V_CB && v->rel_reg != 0xffffu && c->busy[v->rel_reg] == 1 && c->release[v->rel_reg] < until)
      c->release[v->rel_reg] = until;
}

/* a fresh register for result id */
static dxb_val *result(dxb_ctx *c, uint32_t id, unsigned n)
{
   dxb_val *v = &c->val[id];
   unsigned k;
   memset(v, 0, sizeof(*v));
   v->file    = V_TEMP;
   v->n       = (uint8_t)n;
   v->rel_reg = 0xffffu;
   v->reg     = (uint16_t)new_temp(c, c->p.ids[id].last_use, 0);
   for (k = 0; k < 4; k++)
      v->swz[k] = (uint8_t)k;
   return v;
}

/* a scratch register for this instruction alone */
static dxb_val scratch(dxb_ctx *c, unsigned n)
{
   dxb_val v;
   unsigned k;
   memset(&v, 0, sizeof(v));
   v.file    = V_TEMP;
   v.n       = (uint8_t)n;
   v.rel_reg = 0xffffu;
   v.reg     = (uint16_t)new_temp(c, c->index, 0);
   for (k = 0; k < 4; k++)
      v.swz[k] = (uint8_t)k;
   return v;
}

static dxb_val imm(uint32_t a, uint32_t b, uint32_t c_, uint32_t d, unsigned n)
{
   dxb_val v;
   memset(&v, 0, sizeof(v));
   v.file   = V_IMM;
   v.n      = (uint8_t)n;
   v.imm[0] = a; v.imm[1] = b; v.imm[2] = c_; v.imm[3] = d;
   v.rel_reg = 0xffffu;
   return v;
}

static dxb_val spread(const dxb_val *a, unsigned n)
{
   dxb_val v = *a;
   unsigned k;
   if (a->n == 1)
   {
      for (k = 0; k < 4; k++)
      {
         v.swz[k] = a->swz[0];
         v.imm[k] = a->imm[0];
      }
   }
   v.n = (uint8_t)n;
   return v;
}

static const dxb_val *get(dxb_ctx *c, uint32_t id)
{
   const spvp_id *s = &c->p.ids[id];
   dxb_val *v = &c->val[id];
   if (v->file != V_NONE)
      return v;
   if (s->kind == SPVP_CONSTANT)
   {
      *v = imm(s->a, s->a, s->a, s->a, 1);
      return v;
   }
   if (s->kind == SPVP_CONSTANT_COMPOSITE)
   {
      const uint32_t *w = c->p.w + s->first_word;
      unsigned n = s->comps, k;
      uint32_t bits[4];
      for (k = 0; k < 4; k++)
         bits[k] = c->p.ids[w[3 + (k < n ? k : n - 1)]].a;
      *v = imm(bits[0], bits[1], bits[2], bits[3], n);
      return v;
   }
   DXB_FAIL(c);
   return v;
}

/* ---- instructions ---- */

static void op1(dxb_ctx *c, uint32_t op, const dxb_val *d, const dxb_val *a, unsigned ma)
{
   unsigned at = begin(c, op);
   dst_temp(c, d->reg, mask_of(d->n));
   src(c, a, ma);
   end(c, at);
}

static void op2(dxb_ctx *c, uint32_t op, const dxb_val *d, const dxb_val *a, unsigned ma, const dxb_val *b, unsigned mb)
{
   unsigned at = begin(c, op);
   dst_temp(c, d->reg, mask_of(d->n));
   src(c, a, ma);
   src(c, b, mb);
   end(c, at);
}

static void op3(dxb_ctx *c, uint32_t op, const dxb_val *d, const dxb_val *a, const dxb_val *b, const dxb_val *e)
{
   unsigned at = begin(c, op);
   dst_temp(c, d->reg, mask_of(d->n));
   src(c, a, 0);
   src(c, b, 0);
   src(c, e, 0);
   end(c, at);
}

/* mov into components of a register, from the start of a */
static void mov_into(dxb_ctx *c, unsigned reg, unsigned first, const dxb_val *a, unsigned n)
{
   dxb_val s = *a;
   unsigned at, k;
   uint8_t  sw[4];
   for (k = 0; k < 4; k++)
      sw[k] = 0;
   for (k = 0; k < n; k++)
   {
      sw[first + k] = a->swz[k < a->n ? k : (unsigned)(a->n - 1)];
      s.imm[first + k] = a->imm[k < a->n ? k : (unsigned)(a->n - 1)];
   }
   for (k = 0; k < 4; k++)
      s.swz[k] = sw[k];
   s.n = 4;
   at = begin(c, D_MOV);
   dst_temp(c, reg, mask_of(n) << first);
   src(c, &s, 0);
   end(c, at);
}


static void binary(dxb_ctx *c, uint32_t id, uint32_t op, uint32_t a, uint32_t b, unsigned mb, int swap)
{
   unsigned n   = c->p.ids[id].comps;
   dxb_val  va  = spread(get(c, a), n);
   dxb_val  vb  = spread(get(c, b), n);
   dxb_val *d   = result(c, id, n);
   if (swap)
      op2(c, op, d, &vb, mb, &va, 0);
   else
      op2(c, op, d, &va, 0, &vb, mb);
}

/* compares: their operands' width, not the bool's */
static void compare(dxb_ctx *c, uint32_t id, uint32_t op, uint32_t a, uint32_t b, int swap)
{
   binary(c, id, op, a, b, 0, swap);
}

static void sdiv_srem(dxb_ctx *c, uint32_t id, uint32_t a, uint32_t b, int rem)
{
   unsigned n  = c->p.ids[id].comps;
   dxb_val  va = spread(get(c, a), n);
   dxb_val  vb = spread(get(c, b), n);
   dxb_val  ua = scratch(c, n), ub = scratch(c, n), q = scratch(c, n), r = scratch(c, n), s = scratch(c, n);
   dxb_val *d;
   unsigned at;
   op2(c, D_IMAX, &ua, &va, 0, &va, MOD_NEG);
   op2(c, D_IMAX, &ub, &vb, 0, &vb, MOD_NEG);
   at = begin(c, D_UDIV);
   dst_temp(c, q.reg, mask_of(n));
   dst_temp(c, r.reg, mask_of(n));
   src(c, &ua, 0);
   src(c, &ub, 0);
   end(c, at);
   if (rem)
   {
      /* the remainder takes the dividend's sign */
      dxb_val zero = imm(0, 0, 0, 0, n);
      op2(c, D_ILT, &s, &va, 0, &zero, 0);
      d = result(c, id, n);
      at = begin(c, D_MOVC);
      dst_temp(c, d->reg, mask_of(n));
      src(c, &s, 0);
      src(c, &r, MOD_NEG);
      src(c, &r, 0);
      end(c, at);
   }
   else
   {
      dxb_val zero = imm(0, 0, 0, 0, n);
      op2(c, D_XOR, &s, &va, 0, &vb, 0);
      op2(c, D_ILT, &s, &s, 0, &zero, 0);
      d = result(c, id, n);
      at = begin(c, D_MOVC);
      dst_temp(c, d->reg, mask_of(n));
      src(c, &s, 0);
      src(c, &q, MOD_NEG);
      src(c, &q, 0);
      end(c, at);
   }
}

/* GLSL.std.450 */
static void ext_inst(dxb_ctx *c, uint32_t id, const uint32_t *w, unsigned len)
{
   unsigned n = c->p.ids[id].comps;
   uint32_t inst = w[4];
   dxb_val  a = spread(get(c, w[5]), n);
   dxb_val *d;
   switch (inst)
   {
      case 4: /* FAbs */
         d = result(c, id, n);
         op1(c, D_MOV, d, &a, MOD_ABS);
         return;
      case 6: /* FSign */
      {
         dxb_val zero = imm(0, 0, 0, 0, n), one = imm(0x3f800000u, 0x3f800000u, 0x3f800000u, 0x3f800000u, n);
         dxb_val mone = imm(0xbf800000u, 0xbf800000u, 0xbf800000u, 0xbf800000u, n);
         dxb_val pos = scratch(c, n), neg = scratch(c, n);
         op2(c, D_LT, &pos, &zero, 0, &a, 0);
         op2(c, D_LT, &neg, &a, 0, &zero, 0);
         d = result(c, id, n);
         op3(c, D_MOVC, d, &pos, &one, &zero);
         op3(c, D_MOVC, d, &neg, &mone, d);
         return;
      }
      case 8: /* Floor */
         d = result(c, id, n);
         op1(c, D_ROUND_NI, d, &a, 0);
         return;
      case 10: /* Fract */
         d = result(c, id, n);
         op1(c, D_FRC, d, &a, 0);
         return;
      case 13: /* Sin */
      {
         unsigned at;
         d = result(c, id, n);
         at = begin(c, D_SINCOS);
         dst_temp(c, d->reg, mask_of(n));
         dst_null(c);
         src(c, &a, 0);
         end(c, at);
         return;
      }
      case 26: /* Pow: 2^(b * log2 a) */
      {
         dxb_val b = spread(get(c, w[6]), n), t = scratch(c, n);
         op1(c, D_LOG, &t, &a, 0);
         op2(c, D_MUL, &t, &t, 0, &b, 0);
         d = result(c, id, n);
         op1(c, D_EXP, d, &t, 0);
         return;
      }
      case 30: /* Log2 */
         d = result(c, id, n);
         op1(c, D_LOG, d, &a, 0);
         return;
      case 37: /* FMin */
      case 40: /* FMax */
      {
         dxb_val b = spread(get(c, w[6]), n);
         d = result(c, id, n);
         op2(c, inst == 37 ? D_MIN : D_MAX, d, &a, 0, &b, 0);
         return;
      }
      case 43: /* FClamp: min(max(x, lo), hi) */
      {
         dxb_val lo = spread(get(c, w[6]), n), hi = spread(get(c, w[7]), n);
         d = result(c, id, n);
         op2(c, D_MAX, d, &a, 0, &lo, 0);
         op2(c, D_MIN, d, d, 0, &hi, 0);
         return;
      }
      case 46: /* FMix: a + (b - a) * t */
      {
         dxb_val b = spread(get(c, w[6]), n), t = spread(get(c, w[7]), n), diff = scratch(c, n);
         op2(c, D_ADD, &diff, &b, 0, &a, MOD_NEG);
         d = result(c, id, n);
         op3(c, D_MAD, d, &diff, &t, &a);
         return;
      }
      case 48: /* Step(edge, x): x >= edge */
      {
         dxb_val x = spread(get(c, w[6]), n), one = imm(0x3f800000u, 0x3f800000u, 0x3f800000u, 0x3f800000u, n);
         d = result(c, id, n);
         op2(c, D_GE, d, &x, 0, &a, 0);
         op2(c, D_AND, d, d, 0, &one, 0);
         return;
      }
      default:
         break;
   }
   (void)len;
   DXB_FAIL(c);
}

/* ---- variables ---- */

static unsigned storage(const dxb_ctx *c, uint32_t var) { return c->p.ids[var].a; }

static int builtin(const dxb_ctx *c, uint32_t var)
{
   return (c->p.ids[var].flags & SPVP_F_HAS_BUILTIN) ? (int)c->p.deco[var].builtin : -1;
}

/* the input register of a variable: the position first, then locations */
static unsigned io_reg(const dxb_ctx *c, uint32_t var)
{
   if (builtin(c, var) == SPVP_BI_POSITION || builtin(c, var) == SPVP_BI_FRAG_COORD)
      return 0;
   if (c->p.stage == 0 && storage(c, var) == SPVP_SC_INPUT)
      return c->p.deco[var].location;
   if (c->p.stage == 4 && storage(c, var) == SPVP_SC_OUTPUT)
      return c->p.deco[var].location;
   return 1 + c->p.deco[var].location;
}

static unsigned clip_reg(const dxb_ctx *c)
{
   unsigned i, top = 0;
   for (i = 0; i < c->p.n_vars; i++)
   {
      uint32_t v = c->p.vars[i];
      if (storage(c, v) == SPVP_SC_OUTPUT && (c->p.ids[v].flags & SPVP_F_HAS_LOCATION)
          && 2 + c->p.deco[v].location > top)
         top = 2 + c->p.deco[v].location;
   }
   return top ? top : 1;
}

/* the cb register and byte offset a chain into a block reaches */
static int block_member(dxb_ctx *c, const dxb_ptr *pt, unsigned *cb, uint32_t *offset, uint32_t *stride)
{
   uint32_t var = pt->var, member;
   uint32_t pointee = spvp_pointee(&c->p, var);
   const spvp_struct_info *s = spvp_struct(&c->p, pointee);
   unsigned sc = storage(c, var);
   if (!s || !pt->count || c->p.ids[pt->idx[0]].kind != SPVP_CONSTANT)
      DXB_REFUSE;
   member = c->p.ids[pt->idx[0]].a;
   if (member >= s->count)
      DXB_REFUSE;
   if (sc == SPVP_SC_PUSH_CONSTANT)
      *cb = c->b->push_cbv;
   else
   {
      uint32_t binding = c->p.deco[var].binding;
      if (binding >= DX_MAX_BINDINGS || c->b->cbv[binding] == DX_NONE)
         DXB_REFUSE;
      *cb = c->b->cbv[binding];
   }
   *offset = s->offset[member];
   *stride = c->p.ids[s->member_type[member]].kind == SPVP_TYPE_ARRAY
      ? c->p.deco[s->member_type[member]].array_stride : 0;
   if (*cb >= 32)
      DXB_REFUSE;
   c->cb_used |= 1u << *cb;
   {
      uint32_t size = s->offset[s->count - 1] + spvp_type_size(&c->p, s->member_type[s->count - 1]);
      unsigned i;
      for (i = 0; i < s->count; i++)
      {
         uint32_t e = s->offset[i] + spvp_type_size(&c->p, s->member_type[i]);
         if (e > size)
            size = e;
      }
      if ((size + 15) / 16 > c->cb_size[*cb])
         c->cb_size[*cb] = (uint16_t)((size + 15) / 16);
   }
   return 0;
}

/* an index for a relative operand: an immediate, or a register a value
 * held until `until`; an input or a cbuffer value is copied first */
static dxb_val index_of(dxb_ctx *c, uint32_t id, uint32_t until)
{
   const dxb_val *ix = get(c, id);
   dxb_val t;
   if (ix->file == V_IMM || (ix->file == V_TEMP && ix->rel_reg == 0xffffu))
   {
      hold(c, ix, until);
      return *ix;
   }
   t = scratch(c, 1);
   c->release[t.reg] = until;
   mov_into(c, t.reg, 0, ix, 1);
   return t;
}

static void load(dxb_ctx *c, uint32_t id, uint32_t pointer)
{
   unsigned n = c->p.ids[id].comps;
   const spvp_id *pid = &c->p.ids[pointer];
   dxb_val *d;
   unsigned k;

   if (pid->kind == SPVP_VARIABLE)
   {
      unsigned sc = storage(c, pointer);
      if (sc == SPVP_SC_UNIFORM_CONSTANT)
      {
         uint32_t binding = c->p.deco[pointer].binding;
         dxb_val *v = &c->val[id];
         memset(v, 0, sizeof(*v));
         v->file    = V_IMAGE;
         v->cb      = (uint8_t)binding;
         v->rel_reg = 0xffffu;
         return;
      }
      if (sc == SPVP_SC_INPUT)
      {
         dxb_val *v = &c->val[id];
         memset(v, 0, sizeof(*v));
         v->file    = V_INPUT;
         v->n       = (uint8_t)n;
         v->reg     = (uint16_t)io_reg(c, pointer);
         v->rel_reg = 0xffffu;
         for (k = 0; k < 4; k++)
            v->swz[k] = (uint8_t)k;
         return;
      }
      /* a local or an output: copied, as it may be written again */
      {
         dxb_val s;
         memset(&s, 0, sizeof(s));
         s.file    = V_TEMP;
         s.n       = (uint8_t)n;
         s.reg     = c->var_reg[pointer];
         s.rel_reg = 0xffffu;
         for (k = 0; k < 4; k++)
            s.swz[k] = (uint8_t)k;
         d = result(c, id, n);
         op1(c, D_MOV, d, &s, 0);
      }
      return;
   }

   if (pid->kind == SPVP_VALUE && c->ptr[pointer].var)
   {
      const dxb_ptr *pt = &c->ptr[pointer];
      unsigned sc = storage(c, pt->var);
      if (sc == SPVP_SC_FUNCTION)
      {
         /* x#[index] */
         dxb_val ixv = index_of(c, pt->idx[0], c->index);
         const dxb_val *ix = &ixv;
         unsigned at;
         d = result(c, id, n);
         at = begin(c, D_MOV);
         dst_temp(c, d->reg, mask_of(n));
         if (ix->file == V_IMM)
         {
            tok(c, 2u | 1u << 2 | 0xe4u << 4 | (uint32_t)R_INDEXABLE << 12 | 2u << 20);
            tok(c, c->var_reg[pt->var]);
            tok(c, ix->imm[0]);
         }
         else if (ix->file == V_TEMP)
         {
            tok(c, 2u | 1u << 2 | 0xe4u << 4 | (uint32_t)R_INDEXABLE << 12 | 2u << 20 | 2u << 25);
            tok(c, c->var_reg[pt->var]);
            tok(c, 2u | 2u << 2 | (uint32_t)ix->swz[0] << 4 | (uint32_t)R_TEMP << 12 | 1u << 20);
            tok(c, ix->reg);
         }
         else
            DXB_FAIL(c);
         end(c, at);
         return;
      }
      if (sc == SPVP_SC_UNIFORM || sc == SPVP_SC_PUSH_CONSTANT)
      {
         unsigned cb;
         uint32_t offset, stride;
         dxb_val *v;
         if (block_member(c, pt, &cb, &offset, &stride))
         {
            DXB_FAIL(c);
            return;
         }
         if (pt->count == 2)
         {
            dxb_val ixv = index_of(c, pt->idx[1], c->p.ids[id].last_use);
            const dxb_val *ix = &ixv;
            if (ix->file == V_IMM)
               offset += stride * ix->imm[0];
            else if (stride == 16 && ix->file == V_TEMP)
            {
               v = &c->val[id];
               memset(v, 0, sizeof(*v));
               v->file     = V_CB;
               v->n        = (uint8_t)n;
               v->cb       = (uint8_t)cb;
               v->reg      = (uint16_t)(offset / 16);
               v->rel_reg  = ix->reg;
               v->rel_comp = ix->swz[0];
               for (k = 0; k < 4; k++)
                  v->swz[k] = (uint8_t)k;
               hold(c, ix, c->p.ids[id].last_use);
               c->cb_dynamic |= 1u << cb;
               return;
            }
            else
            {
               DXB_FAIL(c);
               return;
            }
         }
         if ((offset & 3) || (offset & 15) + 4 * n > 16)
         {
            DXB_FAIL(c);
            return;
         }
         v = &c->val[id];
         memset(v, 0, sizeof(*v));
         v->file    = V_CB;
         v->n       = (uint8_t)n;
         v->cb      = (uint8_t)cb;
         v->reg     = (uint16_t)(offset / 16);
         v->rel_reg = 0xffffu;
         for (k = 0; k < 4; k++)
            v->swz[k] = (uint8_t)((offset & 15) / 4 + (k < n ? k : n - 1));
         return;
      }
   }
   DXB_FAIL(c);
}

static void store(dxb_ctx *c, uint32_t pointer, uint32_t value)
{
   const spvp_id *pid = &c->p.ids[pointer];
   const dxb_val *v = get(c, value);
   unsigned n = c->p.ids[value].comps ? c->p.ids[value].comps : v->n;

   if (pid->kind == SPVP_VARIABLE)
   {
      mov_into(c, c->var_reg[pointer], 0, v, n);
      return;
   }
   if (pid->kind == SPVP_VALUE && c->ptr[pointer].var)
   {
      const dxb_ptr *pt = &c->ptr[pointer];
      unsigned sc = storage(c, pt->var);
      const dxb_val *ix = get(c, pt->idx[0]);
      if (ix->file != V_IMM)
      {
         DXB_FAIL(c);
         return;
      }
      if (sc == SPVP_SC_FUNCTION)
      {
         unsigned at = begin(c, D_MOV);
         dxb_val s = spread(v, n);
         tok(c, 2u | mask_of(n) << 4 | (uint32_t)R_INDEXABLE << 12 | 2u << 20);
         tok(c, c->var_reg[pt->var]);
         tok(c, ix->imm[0]);
         src(c, &s, 0);
         end(c, at);
         return;
      }
      if (sc == SPVP_SC_OUTPUT && builtin(c, pt->var) == SPVP_BI_CLIP_DISTANCE && ix->imm[0] == 0)
      {
         mov_into(c, c->var_reg[pt->var], 0, v, 1);
         return;
      }
   }
   DXB_FAIL(c);
}

/* ---- images ---- */

static const dxb_val *image_of(dxb_ctx *c, uint32_t id)
{
   const dxb_val *v = get(c, id);
   if (v->file != V_IMAGE || v->cb >= DX_MAX_BINDINGS)
   {
      DXB_FAIL(c);
      return NULL;
   }
   return v;
}

static void res_operand(dxb_ctx *c, unsigned type, unsigned reg)
{
   tok(c, 2u | 1u << 2 | 0xe4u << 4 | (uint32_t)type << 12 | 1u << 20);
   tok(c, reg);
}

static void sampler_operand(dxb_ctx *c, unsigned reg)
{
   tok(c, (uint32_t)R_SAMPLER << 12 | 1u << 20);
   tok(c, reg);
}

static int srv_of(dxb_ctx *c, const dxb_val *img, int is_uint, int ms, unsigned *t)
{
   unsigned binding = img->cb;
   if (c->b->srv[binding] == DX_NONE)
   {
      DXB_FAIL(c);
      DXB_REFUSE;
   }
   *t = c->b->srv[binding];
   c->srv_used |= 1u << binding;
   if (is_uint)
      c->srv_uint |= 1u << binding;
   if (ms)
      c->srv_ms |= 1u << binding;
   return 0;
}

static void sample(dxb_ctx *c, uint32_t id, const uint32_t *w, int explicit_lod)
{
   const dxb_val *img = image_of(c, w[3]);
   dxb_val coord, *d;
   unsigned t, s, at;
   if (!img || srv_of(c, img, 0, 0, &t))
      return;
   if (c->b->sampler[img->cb] == DX_NONE)
   {
      DXB_FAIL(c);
      return;
   }
   s = c->b->sampler[img->cb];
   c->sampler_used |= 1u << img->cb;
   coord = *get(c, w[4]);
   d = result(c, id, 4);
   at = begin(c, explicit_lod ? D_SAMPLE_L : D_SAMPLE);
   dst_temp(c, d->reg, 0xf);
   src(c, &coord, 0);
   res_operand(c, R_RESOURCE, t);
   sampler_operand(c, s);
   if (explicit_lod)
   {
      const dxb_val *lod = get(c, w[6]);
      src(c, lod, 0);
   }
   end(c, at);
}

static void fetch(dxb_ctx *c, uint32_t id, const uint32_t *w)
{
   /* OpImageFetch: the image came from OpImage of a loaded sampled image */
   const dxb_val *img = image_of(c, w[3]);
   uint32_t img_type;
   int is_uint, ms;
   unsigned t, at;
   dxb_val *d, addr;
   const dxb_val *coord = get(c, w[4]);
   if (!img)
      return;
   img_type = c->p.ids[w[3]].type;
   is_uint  = c->p.ids[img_type].scalar == SPVP_UINT;
   ms       = c->p.ids[img_type].b != 0;
   if (srv_of(c, img, is_uint, ms, &t))
      return;
   addr = scratch(c, 4);
   mov_into(c, addr.reg, 0, coord, 2);
   if (!ms)
   {
      dxb_val lod = *get(c, w[6]);
      dxb_val zl  = imm(0, 0, 0, 0, 1);
      mov_into(c, addr.reg, 2, &zl, 1);
      mov_into(c, addr.reg, 3, &lod, 1);
   }
   d = result(c, id, 4);
   at = begin(c, ms ? D_LD_MS : D_LD);
   dst_temp(c, d->reg, 0xf);
   src(c, &addr, 0);
   res_operand(c, R_RESOURCE, t);
   if (ms)
      src(c, get(c, w[6]), 0);
   end(c, at);
}

static void query_size(dxb_ctx *c, uint32_t id, const uint32_t *w, int with_lod)
{
   const dxb_val *img = image_of(c, w[3]);
   uint32_t img_type;
   unsigned t, at;
   dxb_val lod0 = imm(0, 0, 0, 0, 1), *d;
   if (!img)
      return;
   img_type = c->p.ids[w[3]].type;
   if (srv_of(c, img, c->p.ids[img_type].scalar == SPVP_UINT, c->p.ids[img_type].b != 0, &t))
      return;
   d = result(c, id, 2);
   at = begin(c, D_RESINFO | 2u << 11); /* uint */
   dst_temp(c, d->reg, 0x3);
   src(c, with_lod ? get(c, w[4]) : &lod0, 0);
   res_operand(c, R_RESOURCE, t);
   end(c, at);
}

static int uav_of(dxb_ctx *c, uint32_t var_or_load, unsigned *u)
{
   const dxb_val *img = image_of(c, var_or_load);
   if (!img)
      DXB_REFUSE;
   if (c->b->uav[img->cb] == DX_NONE)
   {
      DXB_FAIL(c);
      DXB_REFUSE;
   }
   *u = c->b->uav[img->cb];
   c->uav_used |= 1u << img->cb;
   return 0;
}

static void image_read(dxb_ctx *c, uint32_t id, const uint32_t *w)
{
   unsigned u, at;
   dxb_val *d;
   dxb_val coord;
   if (uav_of(c, w[3], &u))
      return;
   coord = *get(c, w[4]);
   d = result(c, id, 4);
   at = begin(c, D_LD_UAV_TYPED);
   dst_temp(c, d->reg, 0xf);
   src(c, &coord, 0);
   res_operand(c, R_UAV, u);
   end(c, at);
}

static void image_write(dxb_ctx *c, const uint32_t *w)
{
   unsigned u, at;
   dxb_val coord, value;
   if (uav_of(c, w[1], &u))
      return;
   coord = *get(c, w[2]);
   value = spread(get(c, w[3]), 4);
   at = begin(c, D_STORE_UAV_TYPED);
   tok(c, 2u | 0xfu << 4 | (uint32_t)R_UAV << 12 | 1u << 20);
   tok(c, u);
   src(c, &coord, 0);
   src(c, &value, 0);
   end(c, at);
}

/* ---- control flow ---- */

static void branch_conditional(dxb_ctx *c, const uint32_t *w, uint32_t merge)
{
   const dxb_val *cond = get(c, w[1]);
   unsigned at;
   if (c->n_ifs >= DXB_MAX_DEPTH)
   {
      DXB_FAIL(c);
      return;
   }
   c->ifs[c->n_ifs].else_label  = w[3];
   c->ifs[c->n_ifs].merge_label = merge;
   c->n_ifs++;
   at = begin(c, D_IF | 1u << 18); /* if_nz */
   {
      dxb_val s = *cond;
      s.n = 1;
      src(c, &s, 0);
   }
   end(c, at);
}

static void label(dxb_ctx *c, uint32_t id)
{
   if (!c->n_ifs)
      return;
   if (id == c->ifs[c->n_ifs - 1].else_label && id != c->ifs[c->n_ifs - 1].merge_label)
   {
      c->dead = 0;
      tok(c, D_ELSE | 1u << 24);
   }
   else if (id == c->ifs[c->n_ifs - 1].merge_label)
   {
      c->dead = 0;
      tok(c, D_ENDIF | 1u << 24);
      c->n_ifs--;
   }
}

/* ---- the function ---- */

static void copy_outputs(dxb_ctx *c)
{
   unsigned i, at;
   for (i = 0; i < c->p.n_vars; i++)
   {
      uint32_t v = c->p.vars[i];
      unsigned n = c->p.ids[v].comps;
      int bi = builtin(c, v);
      dxb_val s;
      unsigned k;
      if (storage(c, v) != SPVP_SC_OUTPUT)
         continue;
      memset(&s, 0, sizeof(s));
      s.file    = V_TEMP;
      s.reg     = c->var_reg[v];
      s.rel_reg = 0xffffu;
      for (k = 0; k < 4; k++)
         s.swz[k] = (uint8_t)k;
      if (bi == SPVP_BI_CLIP_DISTANCE)
         n = 1;
      s.n = (uint8_t)n;
      if (bi == SPVP_BI_FRAG_DEPTH)
      {
         at = begin(c, D_MOV);
         tok(c, 1u | (uint32_t)R_DEPTH << 12);
         src(c, &s, 0);
         end(c, at);
         continue;
      }
      at = begin(c, D_MOV);
      tok(c, 2u | mask_of(n) << 4 | (uint32_t)R_OUTPUT << 12 | 1u << 20);
      tok(c, bi == SPVP_BI_CLIP_DISTANCE ? clip_reg(c) : io_reg(c, v));
      src(c, &s, 0);
      end(c, at);
      if (bi == SPVP_BI_POSITION)
      {
         /* D3D's clip space has y up */
         dxb_val y = s;
         y.n = 1;
         y.swz[0] = 1;
         at = begin(c, c->b->flip_cbv != DX_NONE ? D_MUL : D_MOV);
         tok(c, 2u | 2u << 4 | (uint32_t)R_OUTPUT << 12 | 1u << 20);
         tok(c, 0);
         src(c, &y, MOD_NEG);
         if (c->b->flip_cbv != DX_NONE)
         {
            dxb_val f;
            memset(&f, 0, sizeof(f));
            f.file    = V_CB;
            f.n       = 1;
            f.cb      = c->b->flip_cbv;
            f.rel_reg = 0xffffu;
            src(c, &f, 0);
            c->uses_flip = 1;
         }
         end(c, at);
      }
   }
}

static void translate(dxb_ctx *c)
{
   const uint32_t *words = c->p.w;
   unsigned at;
   uint32_t pending_merge = 0;

   /* the parser counted instructions from the module's start */
   {
      unsigned i, start = 0;
      for (i = 5; i < c->p.code_begin; i += words[i] >> 16)
         start++;
      c->index = start;
   }

   for (at = c->p.code_begin; at < c->p.code_end && !c->overflow; c->index++)
   {
      unsigned len = words[at] >> 16, op = words[at] & 0xffffu;
      const uint32_t *w = words + at;
      at += len;

      free_dead(c);

      if (op == 248) /* OpLabel */
      {
         label(c, w[1]);
         continue;
      }
      if (c->dead)
         continue;

      switch (op)
      {
         case 54: /* OpFunction */
         case 59: /* OpVariable: given registers before */
         case 249: /* OpBranch */
            break;
         case 247: /* OpSelectionMerge */
            pending_merge = w[1];
            break;
         case 250: /* OpBranchConditional */
            branch_conditional(c, w, pending_merge);
            pending_merge = 0;
            break;
         case 252: /* OpKill */
         {
            dxb_val t = imm(0xffffffffu, 0, 0, 0, 1);
            unsigned b = begin(c, D_DISCARD | 1u << 18);
            src(c, &t, 0);
            end(c, b);
            c->dead = 1;
            break;
         }
         case 253: /* OpReturn */
            copy_outputs(c);
            tok(c, D_RET | 1u << 24);
            c->returned = 1;
            break;
         case 61: /* OpLoad */
            load(c, w[2], w[3]);
            break;
         case 62: /* OpStore */
            store(c, w[1], w[2]);
            break;
         case 65: /* OpAccessChain */
         {
            dxb_ptr *pt = &c->ptr[w[2]];
            pt->var    = w[3];
            pt->count  = (uint8_t)(len - 4);
            pt->idx[0] = len > 4 ? w[4] : 0;
            pt->idx[1] = len > 5 ? w[5] : 0;
            if (len > 6)
               DXB_FAIL(c);
            break;
         }
         case 79: /* OpVectorShuffle of one vector */
         {
            const dxb_val *a = get(c, w[3]);
            dxb_val *v = &c->val[w[2]];
            unsigned k, n = len - 5;
            if (w[3] != w[4])
               DXB_FAIL(c);
            *v = *a;
            v->n = (uint8_t)n;
            for (k = 0; k < n; k++)
               v->swz[k] = a->swz[w[5 + k] < a->n ? w[5 + k] : (uint32_t)(a->n - 1)];
            hold(c, a, c->p.ids[w[2]].last_use);
            break;
         }
         case 81: /* OpCompositeExtract */
         {
            const dxb_val *a = get(c, w[3]);
            dxb_val *v = &c->val[w[2]];
            *v = *a;
            v->n = 1;
            v->swz[0] = a->swz[w[4] < a->n ? w[4] : 0];
            v->imm[0] = a->imm[w[4] < 4 ? w[4] : 0];
            hold(c, a, c->p.ids[w[2]].last_use);
            break;
         }
         case 80: /* OpCompositeConstruct */
         {
            unsigned n = c->p.ids[w[2]].comps, k, first = 0;
            dxb_val parts[4];
            unsigned count = len - 3;
            dxb_val *d;
            /* read the parts before the result may take one's register */
            for (k = 0; k < count && k < 4; k++)
               parts[k] = *get(c, w[3 + k]);
            d = result(c, w[2], n);
            for (k = 0; k < count && k < 4; k++)
            {
               unsigned pn = c->p.ids[w[3 + k]].comps ? c->p.ids[w[3 + k]].comps : parts[k].n;
               mov_into(c, d->reg, first, &parts[k], pn);
               first += pn;
            }
            break;
         }
         case 100: /* OpImage: the same binding */
            c->val[w[2]] = *get(c, w[3]);
            break;
         case 87: /* OpImageSampleImplicitLod */
            sample(c, w[2], w, 0);
            break;
         case 88: /* OpImageSampleExplicitLod */
            sample(c, w[2], w, 1);
            break;
         case 95: /* OpImageFetch */
            fetch(c, w[2], w);
            break;
         case 103: /* OpImageQuerySizeLod */
            query_size(c, w[2], w, 1);
            break;
         case 104: /* OpImageQuerySize */
            query_size(c, w[2], w, 0);
            break;
         case 98: /* OpImageRead */
            image_read(c, w[2], w);
            break;
         case 99: /* OpImageWrite */
            image_write(c, w);
            break;
         case 110: /* OpConvertFToS */
         {
            unsigned n = c->p.ids[w[2]].comps;
            dxb_val a = spread(get(c, w[3]), n);
            op1(c, D_FTOI, result(c, w[2], n), &a, 0);
            break;
         }
         case 111: /* OpConvertSToF */
         {
            unsigned n = c->p.ids[w[2]].comps;
            dxb_val a = spread(get(c, w[3]), n);
            op1(c, D_ITOF, result(c, w[2], n), &a, 0);
            break;
         }
         case 124: /* OpBitcast */
         {
            unsigned n = c->p.ids[w[2]].comps;
            dxb_val a = spread(get(c, w[3]), n);
            op1(c, D_MOV, result(c, w[2], n), &a, 0);
            break;
         }
         case 126: /* OpSNegate */
         {
            unsigned n = c->p.ids[w[2]].comps;
            dxb_val a = spread(get(c, w[3]), n);
            op1(c, D_INEG, result(c, w[2], n), &a, 0);
            break;
         }
         case 127: /* OpFNegate */
         {
            unsigned n = c->p.ids[w[2]].comps;
            dxb_val a = spread(get(c, w[3]), n);
            op1(c, D_MOV, result(c, w[2], n), &a, MOD_NEG);
            break;
         }
         case 128: binary(c, w[2], D_IADD, w[3], w[4], 0, 0); break;
         case 129: binary(c, w[2], D_ADD, w[3], w[4], 0, 0); break;
         case 130: binary(c, w[2], D_IADD, w[3], w[4], MOD_NEG, 0); break;
         case 131: binary(c, w[2], D_ADD, w[3], w[4], MOD_NEG, 0); break;
         case 132: /* OpIMul: imul null, lo, a, b */
         {
            unsigned n = c->p.ids[w[2]].comps, b;
            dxb_val va = spread(get(c, w[3]), n), vb = spread(get(c, w[4]), n);
            dxb_val *d = result(c, w[2], n);
            b = begin(c, D_IMUL);
            dst_null(c);
            dst_temp(c, d->reg, mask_of(n));
            src(c, &va, 0);
            src(c, &vb, 0);
            end(c, b);
            break;
         }
         case 133: binary(c, w[2], D_MUL, w[3], w[4], 0, 0); break;
         case 135: sdiv_srem(c, w[2], w[3], w[4], 0); break;
         case 136: binary(c, w[2], D_DIV, w[3], w[4], 0, 0); break;
         case 138: sdiv_srem(c, w[2], w[3], w[4], 1); break;
         case 148: /* OpDot */
         {
            unsigned n = c->p.ids[w[3]].comps;
            dxb_val va = *get(c, w[3]), vb = *get(c, w[4]);
            dxb_val *d = result(c, w[2], 1);
            op2(c, n == 2 ? D_DP2 : (n == 3 ? D_DP3 : D_DP4), d, &va, 0, &vb, 0);
            break;
         }
         case 155: /* OpAll */
         {
            dxb_val a = *get(c, w[3]);
            unsigned n = c->p.ids[w[3]].comps, k;
            dxb_val *d = result(c, w[2], 1);
            dxb_val x = a, y = a;
            x.n = y.n = 1;
            x.swz[0] = a.swz[0];
            y.swz[0] = a.swz[1];
            op2(c, D_AND, d, &x, 0, &y, 0);
            for (k = 2; k < n; k++)
            {
               y.swz[0] = a.swz[k];
               op2(c, D_AND, d, d, 0, &y, 0);
            }
            break;
         }
         case 166: binary(c, w[2], D_OR, w[3], w[4], 0, 0); break;
         case 167: binary(c, w[2], D_AND, w[3], w[4], 0, 0); break;
         case 168: /* OpLogicalNot */
         {
            unsigned n = c->p.ids[w[2]].comps;
            dxb_val a = spread(get(c, w[3]), n);
            op1(c, D_NOT, result(c, w[2], n), &a, 0);
            break;
         }
         case 169: /* OpSelect */
         {
            unsigned n = c->p.ids[w[2]].comps;
            dxb_val cond = spread(get(c, w[3]), n), a = spread(get(c, w[4]), n), b = spread(get(c, w[5]), n);
            op3(c, D_MOVC, result(c, w[2], n), &cond, &a, &b);
            break;
         }
         case 170: compare(c, w[2], D_IEQ, w[3], w[4], 0); break;
         case 171: compare(c, w[2], D_INE, w[3], w[4], 0); break;
         case 173: compare(c, w[2], D_ILT, w[3], w[4], 1); break; /* a > b: b < a */
         case 175: compare(c, w[2], D_IGE, w[3], w[4], 0); break;
         case 177: compare(c, w[2], D_ILT, w[3], w[4], 0); break;
         case 179: compare(c, w[2], D_IGE, w[3], w[4], 1); break; /* a <= b: b >= a */
         case 180: compare(c, w[2], D_EQ, w[3], w[4], 0); break;
         case 183: compare(c, w[2], D_NE, w[3], w[4], 0); break;
         case 184: compare(c, w[2], D_LT, w[3], w[4], 0); break;
         case 186: compare(c, w[2], D_LT, w[3], w[4], 1); break;
         case 188: compare(c, w[2], D_GE, w[3], w[4], 1); break;
         case 190: compare(c, w[2], D_GE, w[3], w[4], 0); break;
         case 195: binary(c, w[2], D_ISHR, w[3], w[4], 0, 0); break;
         case 197: binary(c, w[2], D_OR, w[3], w[4], 0, 0); break;
         case 199: binary(c, w[2], D_AND, w[3], w[4], 0, 0); break;
         case 207: /* OpDPdx */
         case 208: /* OpDPdy */
         {
            unsigned n = c->p.ids[w[2]].comps;
            dxb_val a = spread(get(c, w[3]), n);
            op1(c, op == 207 ? D_DERIV_RTX : D_DERIV_RTY, result(c, w[2], n), &a, 0);
            break;
         }
         case 209: /* OpFwidth: |ddx| + |ddy| */
         {
            unsigned n = c->p.ids[w[2]].comps;
            dxb_val a = spread(get(c, w[3]), n), x = scratch(c, n), y = scratch(c, n);
            op1(c, D_DERIV_RTX, &x, &a, 0);
            op1(c, D_DERIV_RTY, &y, &a, 0);
            op2(c, D_ADD, result(c, w[2], n), &x, MOD_ABS, &y, MOD_ABS);
            break;
         }
         case 12: /* OpExtInst */
            if (w[3] != c->p.glsl)
               DXB_FAIL(c);
            else
               ext_inst(c, w[2], w, len);
            break;
         default:
            DXB_FAIL(c);
            break;
      }
   }
   if (c->n_ifs)
      DXB_FAIL(c);
   if (!c->returned)
   {
      /* killed at the top: the rest was never reached */
      copy_outputs(c);
      tok(c, D_RET | 1u << 24);
   }
}

/* ---- declarations and the container ---- */

static void give_registers(dxb_ctx *c)
{
   unsigned i;
   uint32_t id;
   for (i = 0; i < c->p.n_vars; i++)
   {
      uint32_t v = c->p.vars[i];
      if (storage(c, v) == SPVP_SC_OUTPUT)
         c->var_reg[v] = (uint16_t)new_temp(c, 0, 1);
   }
   for (id = 1; id < c->p.bound; id++)
   {
      const spvp_id *s = &c->p.ids[id];
      uint32_t pointee;
      if (s->kind != SPVP_VARIABLE || s->a != SPVP_SC_FUNCTION)
         continue;
      pointee = c->p.ids[s->type].a;
      if (c->p.ids[pointee].kind == SPVP_TYPE_ARRAY)
      {
         if (c->indexables >= 32)
         {
            DXB_FAIL(c);
            return;
         }
         c->idx_len[c->indexables] = (uint16_t)c->p.ids[pointee].b;
         c->var_reg[id] = (uint16_t)c->indexables++;
      }
      else
         c->var_reg[id] = (uint16_t)new_temp(c, 0, 1);
   }
}

static void dcl_reg(dxb_ctx *c, uint32_t op, unsigned type, unsigned reg, unsigned mask)
{
   unsigned at = c->n_decl;
   dtok(c, op);
   dtok(c, 2u | mask << 4 | (uint32_t)type << 12 | 1u << 20);
   dtok(c, reg);
   (void)at;
}

static void patch_len(dxb_ctx *c, unsigned at)
{
   c->decl[at] |= (uint32_t)(c->n_decl - at) << 24;
}

static int is_int_scalar(int s) { return s == SPVP_SINT || s == SPVP_UINT; }

static void declarations(dxb_ctx *c)
{
   unsigned i, at;
   uint32_t bit;

   at = c->n_decl;
   dtok(c, D_DCL_GLOBAL_FLAGS | 1u << 11); /* refactoring allowed */
   patch_len(c, at);

   if (c->uses_flip)
   {
      c->cb_used |= 1u << c->b->flip_cbv;
      if (!c->cb_size[c->b->flip_cbv])
         c->cb_size[c->b->flip_cbv] = 1;
   }
   for (i = 0; i < 32; i++)
   {
      if (!(c->cb_used & (1u << i)))
         continue;
      at = c->n_decl;
      dtok(c, D_DCL_CB | ((c->cb_dynamic >> i) & 1u) << 11);
      dtok(c, 2u | 1u << 2 | 0xe4u << 4 | (uint32_t)R_CB << 12 | 2u << 20);
      dtok(c, i);
      dtok(c, c->cb_size[i] ? c->cb_size[i] : 1);
      patch_len(c, at);
   }
   for (i = 0; i < DX_MAX_BINDINGS; i++)
   {
      if (!(c->sampler_used & (1u << i)))
         continue;
      at = c->n_decl;
      dtok(c, D_DCL_SAMPLER);
      dtok(c, (uint32_t)R_SAMPLER << 12 | 1u << 20);
      dtok(c, c->b->sampler[i]);
      patch_len(c, at);
   }
   for (i = 0; i < DX_MAX_BINDINGS; i++)
   {
      uint32_t rt;
      if (!(c->srv_used & (1u << i)))
         continue;
      rt = (c->srv_uint >> i) & 1u ? 4u : 5u;
      at = c->n_decl;
      dtok(c, D_DCL_RESOURCE | ((c->srv_ms >> i) & 1u ? 4u : 3u) << 11);
      dtok(c, (uint32_t)R_RESOURCE << 12 | 1u << 20);
      dtok(c, c->b->srv[i]);
      dtok(c, rt | rt << 4 | rt << 8 | rt << 12);
      patch_len(c, at);
   }
   for (i = 0; i < DX_MAX_BINDINGS; i++)
   {
      if (!(c->uav_used & (1u << i)))
         continue;
      at = c->n_decl;
      dtok(c, D_DCL_UAV_TYPED | 3u << 11);
      dtok(c, (uint32_t)R_UAV << 12 | 1u << 20);
      dtok(c, c->b->uav[i]);
      dtok(c, 5u | 5u << 4 | 5u << 8 | 5u << 12);
      patch_len(c, at);
   }

   /* inputs */
   for (i = 0; i < c->p.n_vars; i++)
   {
      uint32_t v = c->p.vars[i];
      unsigned n = c->p.ids[v].comps;
      int bi = builtin(c, v);
      if (storage(c, v) != SPVP_SC_INPUT)
         continue;
      at = c->n_decl;
      if (c->p.stage == 0)
         dcl_reg(c, D_DCL_INPUT, R_INPUT, io_reg(c, v), mask_of(n));
      else if (bi == SPVP_BI_FRAG_COORD)
      {
         dcl_reg(c, D_DCL_INPUT_PS_SIV | 4u << 11, R_INPUT, 0, 0xf);
         dtok(c, 1); /* position */
      }
      else
      {
         unsigned mode = 2; /* linear */
         if ((c->p.ids[v].flags & SPVP_F_FLAT) || is_int_scalar(c->p.ids[v].scalar))
            mode = 1;
         else if (c->p.ids[v].flags & SPVP_F_NOPERSPECTIVE)
            mode = 4;
         dcl_reg(c, D_DCL_INPUT_PS | mode << 11, R_INPUT, io_reg(c, v), mask_of(n));
      }
      patch_len(c, at);
   }
   /* outputs */
   for (i = 0; i < c->p.n_vars; i++)
   {
      uint32_t v = c->p.vars[i];
      unsigned n = c->p.ids[v].comps;
      int bi = builtin(c, v);
      if (storage(c, v) != SPVP_SC_OUTPUT)
         continue;
      at = c->n_decl;
      if (bi == SPVP_BI_FRAG_DEPTH)
      {
         dtok(c, D_DCL_OUTPUT);
         dtok(c, 1u | (uint32_t)R_DEPTH << 12);
      }
      else if (bi == SPVP_BI_POSITION)
      {
         dcl_reg(c, D_DCL_OUTPUT_SIV, R_OUTPUT, 0, 0xf);
         dtok(c, 1);
      }
      else if (bi == SPVP_BI_CLIP_DISTANCE)
      {
         dcl_reg(c, D_DCL_OUTPUT_SIV, R_OUTPUT, clip_reg(c), 1);
         dtok(c, 2);
      }
      else
         dcl_reg(c, D_DCL_OUTPUT, R_OUTPUT, io_reg(c, v), mask_of(n));
      patch_len(c, at);
   }

   at = c->n_decl;
   dtok(c, D_DCL_TEMPS);
   dtok(c, c->temps);
   patch_len(c, at);
   for (i = 0; i < c->indexables; i++)
   {
      at = c->n_decl;
      dtok(c, D_DCL_INDEXABLE_TEMP);
      dtok(c, i);
      dtok(c, c->idx_len[i]);
      dtok(c, 4);
      patch_len(c, at);
   }
   (void)bit;
}

/* ---- the container ---- */

static int reserve(dx_blob *o, size_t bytes)
{
   if (o->cap >= bytes)
      return 0;
   {
      size_t   cap = bytes + bytes / 2 + 256;
      uint8_t *d   = (uint8_t*)realloc(o->data, cap);
      if (!d)
         return -1;
      o->data = d;
      o->cap  = cap;
   }
   return 0;
}

static void put32(dx_blob *o, uint32_t v)
{
   if (reserve(o, o->size + 4))
      return;
   o->data[o->size++] = (uint8_t)v;
   o->data[o->size++] = (uint8_t)(v >> 8);
   o->data[o->size++] = (uint8_t)(v >> 16);
   o->data[o->size++] = (uint8_t)(v >> 24);
}

static void set32(dx_blob *o, size_t at, uint32_t v)
{
   o->data[at]     = (uint8_t)v;
   o->data[at + 1] = (uint8_t)(v >> 8);
   o->data[at + 2] = (uint8_t)(v >> 16);
   o->data[at + 3] = (uint8_t)(v >> 24);
}

typedef struct sig_elem
{
   const char *name;
   uint32_t index, sysval, type, reg;
   uint8_t  mask, rw;
} sig_elem;

static unsigned signature(dxb_ctx *c, int input, sig_elem *e)
{
   unsigned i, n = 0;
   unsigned want = input ? SPVP_SC_INPUT : SPVP_SC_OUTPUT;
   for (i = 0; i < c->p.n_vars; i++)
   {
      uint32_t v  = c->p.vars[i];
      int      bi = builtin(c, v);
      unsigned comps = c->p.ids[v].comps;
      int      sc = c->p.ids[v].scalar;
      if (storage(c, v) != want)
         continue;
      e[n].type   = sc == SPVP_FLOAT ? 3 : (sc == SPVP_UINT ? 1 : 2);
      e[n].index  = 0;
      e[n].sysval = 0;
      e[n].mask   = (uint8_t)mask_of(comps);
      e[n].rw     = input ? e[n].mask : 0;
      if (bi == SPVP_BI_POSITION || bi == SPVP_BI_FRAG_COORD)
      {
         e[n].name = "SV_Position";
         e[n].sysval = 1;
         e[n].reg  = 0;
         e[n].mask = 0xf;
         if (input)
            e[n].rw = 0x3; /* xy */
      }
      else if (bi == SPVP_BI_CLIP_DISTANCE)
      {
         e[n].name   = "SV_ClipDistance";
         e[n].sysval = 2;
         e[n].reg    = clip_reg(c);
         e[n].mask   = 1;
         e[n].type   = 3;
      }
      else if (bi == SPVP_BI_FRAG_DEPTH)
      {
         e[n].name   = "SV_Depth";
         e[n].reg    = 0xffffffffu;
         e[n].mask   = 1;
         e[n].rw     = 0xe;
         e[n].type   = 3;
      }
      else if (c->p.stage == 4 && !input)
      {
         e[n].name  = "SV_Target";
         e[n].index = c->p.deco[v].location;
         e[n].reg   = c->p.deco[v].location;
      }
      else
      {
         e[n].name  = "TEXCOORD";
         e[n].index = c->p.deco[v].location;
         e[n].reg   = io_reg(c, v);
      }
      if (!input && bi != SPVP_BI_FRAG_DEPTH)
         e[n].rw = (uint8_t)(0xf & ~e[n].mask) & 0; /* every component written */
      n++;
   }
   /* registers in order */
   {
      unsigned a, b;
      for (a = 0; a < n; a++)
         for (b = a + 1; b < n; b++)
            if (e[b].reg < e[a].reg)
            {
               sig_elem t = e[a];
               e[a] = e[b];
               e[b] = t;
            }
   }
   return n;
}

static void put_signature(dx_blob *o, const char *tag, const sig_elem *e, unsigned n)
{
   size_t start, strings;
   unsigned i;
   put32(o, (uint32_t)tag[0] | (uint32_t)tag[1] << 8 | (uint32_t)tag[2] << 16 | (uint32_t)tag[3] << 24);
   put32(o, 0);
   start = o->size;
   put32(o, n);
   put32(o, 8);
   for (i = 0; i < n; i++)
   {
      put32(o, 0); /* name, below */
      put32(o, e[i].index);
      put32(o, e[i].sysval);
      put32(o, e[i].type);
      put32(o, e[i].reg);
      put32(o, (uint32_t)e[i].mask | (uint32_t)e[i].rw << 8);
   }
   strings = o->size;
   for (i = 0; i < n; i++)
   {
      size_t len = strlen(e[i].name) + 1, k;
      set32(o, start + 8 + 24 * i, (uint32_t)(o->size - start));
      if (reserve(o, o->size + len + 4))
         return;
      for (k = 0; k < len; k++)
         o->data[o->size++] = (uint8_t)e[i].name[k];
   }
   while ((o->size - start) & 3)
      o->data[o->size++] = 0;
   set32(o, start - 4, (uint32_t)(o->size - start));
   (void)strings;
}

int dxbc_from_spirv(void *scratch_mem, const uint32_t *spv, unsigned words,
      const dx_bindings *b, dx_blob *out)
{
   dxb_ctx *c = (dxb_ctx*)scratch_mem;
   sig_elem in_e[SPVP_MAX_VARS], out_e[SPVP_MAX_VARS];
   unsigned n_in, n_out, i;
   size_t offsets[3];
   size_t shex;

   memset(c, 0, offsetof(dxb_ctx, p));
   c->b = b;
   if (spvp_parse(&c->p, spv, words))
      DXB_REFUSE;
   if (c->p.stage != 0 && c->p.stage != 4)
      DXB_REFUSE;
   memset(c->val, 0, c->p.bound * sizeof(c->val[0]));
   memset(c->ptr, 0, c->p.bound * sizeof(c->ptr[0]));
   memset(c->var_reg, 0, c->p.bound * sizeof(c->var_reg[0]));

   give_registers(c);
   translate(c);
   if (c->overflow)
      DXB_REFUSE;
   declarations(c);
   if (c->overflow)
      DXB_REFUSE;

   n_in  = signature(c, 1, in_e);
   n_out = signature(c, 0, out_e);

   out->size = 0;
   if (reserve(out, 64 + 4 * (c->n_decl + c->n_code) + 2048))
      DXB_REFUSE;
   /* header: magic, digest, version 1, size, 3 chunks */
   put32(out, 0x43425844u);
   put32(out, 0); put32(out, 0); put32(out, 0); put32(out, 0);
   put32(out, 1);
   put32(out, 0);
   put32(out, 3);
   put32(out, 0); put32(out, 0); put32(out, 0);

   offsets[0] = out->size;
   put_signature(out, "ISGN", in_e, n_in);
   offsets[1] = out->size;
   put_signature(out, "OSGN", out_e, n_out);
   offsets[2] = out->size;

   put32(out, 0x58454853u); /* SHEX */
   put32(out, 0);
   shex = out->size;
   put32(out, (c->p.stage == 0 ? 1u : 0u) << 16 | 0x50u);
   put32(out, 2 + c->n_decl + c->n_code);
   if (reserve(out, out->size + 4 * (c->n_decl + c->n_code)))
      DXB_REFUSE;
   for (i = 0; i < c->n_decl; i++)
      put32(out, c->decl[i]);
   for (i = 0; i < c->n_code; i++)
      put32(out, c->code[i]);
   set32(out, shex - 4, (uint32_t)(out->size - shex));

   for (i = 0; i < 3; i++)
      set32(out, 32 + 4 * i, (uint32_t)offsets[i]);
   set32(out, 24, (uint32_t)out->size);
   dx_container_digest(out->data, out->size);
   return 0;
}
