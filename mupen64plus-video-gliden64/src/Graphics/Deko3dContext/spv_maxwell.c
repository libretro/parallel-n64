/* vk_spirv.c's SPIR-V as Maxwell machine code (GM20B) in a DKSH. C89.
 *
 * Every scalar of a SPIR-V value is its own: a register, a constant
 * buffer's word, an immediate or a predicate. The views of other values
 * (an extract, a shuffle, a negation, a load nothing overwrites) cost no
 * instruction, and a register is free again after the last instruction
 * that reads it or a view of it: the code has no loops, so the order of
 * the words is the order things happen in.
 *
 * A short arm of a selection runs whatever the condition is, only its
 * stores guarded by the condition; a longer one is branched round
 * (SSY, BRA, SYNC). Local arrays, which the generic combiners index, are
 * in the thread's scratch memory.
 *
 * The GPU does not check most dependencies itself: the compiler gives
 * each instruction the cycles to wait before the next one and the
 * barriers it sets and waits for. schedule() does that last. It never
 * assumes less than nouveau does (nv50_ir_target_gm107.cpp). */

#include <stddef.h>
#include <string.h>

#include "spv_maxwell.h"
#include "../D3DContext/spv_parse.h"

#define MXW_MAX_INS     16384
#define MXW_MAX_LABELS  2048
#define MXW_MAX_DEPTH   64
#define MXW_MAX_ARM     24      /* SPIR-V instructions of an arm not branched round */
#define MXW_RZ          255u
#define MXW_PT          7u
#define MXW_GPRS        250u    /* R0 to R249 */
#define MXW_PREDS       5u      /* P0 to P4 hold values, P5 and P6 one instruction's */
#define MXW_FOREVER     0xffffffffu

/* what a scalar is */
enum { MXW_C_NONE = 0, MXW_C_REG, MXW_C_IMM, MXW_C_CB, MXW_C_PRED };

typedef struct mxw_comp
{
   uint8_t  kind;
   uint8_t  reg;       /* register, constant buffer slot or predicate */
   uint8_t  neg;       /* a float's sign flipped; a predicate inverted */
   uint8_t  absolute;
   uint32_t bits;      /* immediate, or the constant buffer's byte offset */
} mxw_comp;

typedef struct mxw_val
{
   uint8_t  n;
   uint8_t  is_image;
   uint16_t binding;
   uint32_t block;     /* the block that made it */
   mxw_comp c[4];
} mxw_val;

/* what an access chain points at */
typedef struct mxw_ptr
{
   uint32_t var;
   uint32_t idx[2];
   uint32_t count;
} mxw_ptr;

enum
{
   MXW_FIXED = 0,      /* a result after six cycles */
   MXW_VARIABLE,       /* a result when its barrier says so */
   MXW_FLOW,           /* ends a block */
   MXW_FLOW_INSIDE,    /* SSY and KIL: the block goes on */
   MXW_GONE            /* taken into another: left out at the end */
};

typedef struct mxw_ins
{
   uint32_t lo, hi;
   uint32_t sched;
   int32_t  label;     /* the branch's; -1 none */
   uint8_t  cls;
   uint8_t  def, ndef;
   uint8_t  pdef;      /* predicates, a bit each */
   uint8_t  psrc;
   uint8_t  nsrcs;
   uint8_t  src[4], nsrc[4];
   uint8_t  rd_bar;    /* a later instruction writes what it reads */
} mxw_ins;

/* the multiplication that made a register, for the addition of it that
 * can be both (fused) */
typedef struct mxw_mul
{
   uint32_t at;        /* its instruction, plus one; 0 none */
   mxw_comp a, b;
} mxw_mul;

typedef struct mxw_if
{
   uint32_t else_label;
   uint32_t merge_label;
   int32_t  l_else, l_merge;
   uint8_t  flat;
   uint8_t  has_else;
   uint8_t  in_else;
   uint8_t  pred, inv;
   uint32_t until;     /* the predicate's own release */
} mxw_if;

typedef struct mxw_ctx
{
   uint8_t        busy[256];          /* 1 until its release, 2 for good */
   uint32_t       release[256];
   uint8_t        pbusy[8];
   uint32_t       prelease[8];
   unsigned       gprs;               /* high water */
   unsigned       n_ins;
   unsigned       n_labels;
   unsigned       n_ifs;
   mxw_if         ifs[MXW_MAX_DEPTH];
   uint32_t       index;              /* the instruction being translated */
   uint32_t       block, blocks;
   int            dead;               /* after a kill: what nothing reaches */
   int            returned;
   int            overflow;
   int            kills;
   int            guarded;            /* stores are guarded by gpred */
   uint8_t        gpred, ginv;
   uint32_t       local_bytes;
   uint32_t       color_mask;         /* the locations written */
   unsigned       colors;
   int            writes_depth;
   uint8_t        in_mask[32], in_mode[32];
   uint8_t        out_mask[32];
   uint8_t        frag_mask;
   uint8_t        clip_written;
   uint32_t       textures, images;   /* the ids used, a bit each */
   uint32_t       code_words;
   mxw_mul        muls[256];
   int            refused_at;
   const mxw_bindings *b;
   uint32_t       control[MXW_CONTROL_SIZE / 4];
   /* what is above is zeroed for each shader; of what is below, only
    * what the module has of it */
   spvp_module    p;
   mxw_val        val[SPVP_MAX_IDS];
   mxw_ptr        ptr[SPVP_MAX_IDS];
   uint8_t        var_reg[SPVP_MAX_IDS];
   uint32_t       var_mem[SPVP_MAX_IDS];
   uint32_t       live[SPVP_MAX_IDS];      /* the last instruction reading it or a view of it */
   uint32_t       next_store[SPVP_MAX_IDS];/* a variable's, from where the walk back is */
   uint8_t        alias[SPVP_MAX_IDS];     /* a load nothing overwrites while it is read */
   uint8_t        stored[SPVP_MAX_IDS];    /* a variable's first store: 1 always run, 2 not */
   int32_t        label_at[MXW_MAX_LABELS];
   mxw_ins        ins[MXW_MAX_INS];
   uint32_t       out[(MXW_MAX_INS / 3 + 8) * 8 + 128];
} mxw_ctx;

size_t mxw_scratch_size(void) { return sizeof(mxw_ctx); }

int mxw_refused_at(const void *scratch)
{
   const mxw_ctx *c = (const mxw_ctx*)scratch;
   return c->refused_at ? c->refused_at : -c->p.refused_at;
}

#define MXW_FAIL(c) do { (c)->overflow = 1; if (!(c)->refused_at) (c)->refused_at = __LINE__; } while (0)

/* ---- instructions ---- */

static void field(mxw_ins *i, unsigned pos, unsigned len, uint32_t v)
{
   uint32_t m = len >= 32 ? 0xffffffffu : (1u << len) - 1u;
   v &= m;
   if (pos < 32)
   {
      i->lo |= v << pos;
      if (pos + len > 32)
         i->hi |= v >> (32 - pos);
   }
   else
      i->hi |= v << (pos - 32);
}

static mxw_ins *begin(mxw_ctx *c, uint32_t hi, unsigned cls)
{
   mxw_ins *i;
   if (c->n_ins >= MXW_MAX_INS)
   {
      MXW_FAIL(c);
      c->n_ins = 0;
   }
   i = &c->ins[c->n_ins++];
   memset(i, 0, sizeof(*i));
   i->hi    = hi;
   i->cls   = (uint8_t)cls;
   i->label = -1;
   field(i, 16, 3, MXW_PT);
   return i;
}

static void guard(mxw_ins *i, unsigned pred, unsigned inv)
{
   i->lo = (i->lo & ~(0xfu << 16)) | (uint32_t)pred << 16 | (uint32_t)inv << 19;
   if (pred != MXW_PT)
      i->psrc |= (uint8_t)(1u << pred);
}

static void dst(mxw_ins *i, unsigned reg, unsigned n)
{
   field(i, 0, 8, reg);
   if (reg != MXW_RZ)
   {
      i->def  = (uint8_t)reg;
      i->ndef = (uint8_t)n;
   }
}

static void gpr(mxw_ins *i, unsigned pos, unsigned reg, unsigned n)
{
   field(i, pos, 8, reg);
   if (reg != MXW_RZ && n)
   {
      i->src[i->nsrcs]    = (uint8_t)reg;
      i->nsrc[i->nsrcs++] = (uint8_t)n;
   }
}

static void pred_src(mxw_ins *i, unsigned pos, unsigned pred)
{
   field(i, pos, 3, pred);
   if (pred != MXW_PT)
      i->psrc |= (uint8_t)(1u << pred);
}

static void pred_dst(mxw_ins *i, unsigned pred)
{
   field(i, 3, 3, pred);
   field(i, 0, 3, MXW_PT);
   if (pred != MXW_PT)
      i->pdef |= (uint8_t)(1u << pred);
}

/* ---- registers ---- */

static void free_dead(mxw_ctx *c)
{
   unsigned r;
   for (r = 0; r < c->gprs; r++)
      if (c->busy[r] == 1 && c->release[r] < c->index)
         c->busy[r] = 0;
   for (r = 0; r < MXW_PREDS; r++)
      if (c->pbusy[r] && c->prelease[r] < c->index)
         c->pbusy[r] = 0;
}

/* @n registers in a row, the first a multiple of @align */
static unsigned new_regs(mxw_ctx *c, unsigned n, unsigned align, uint32_t release)
{
   unsigned r, k;
   for (r = 0; r + n <= MXW_GPRS; r += align)
   {
      for (k = 0; k < n; k++)
         if (c->busy[r + k])
            break;
      if (k == n)
         break;
   }
   if (r + n > MXW_GPRS)
   {
      MXW_FAIL(c);
      return 0;
   }
   for (k = 0; k < n; k++)
   {
      c->busy[r + k]    = release == MXW_FOREVER ? 2 : 1;
      c->release[r + k] = release;
   }
   if (r + n > c->gprs)
      c->gprs = r + n;
   return r;
}

static unsigned align_of(unsigned n) { return n > 2 ? 4 : n; }

static unsigned scratch_reg(mxw_ctx *c) { return new_regs(c, 1, 1, c->index); }

/* a predicate for a value, or MXW_PT where all are taken */
static unsigned new_pred(mxw_ctx *c, uint32_t release)
{
   unsigned p;
   for (p = 0; p < MXW_PREDS; p++)
      if (!c->pbusy[p])
      {
         c->pbusy[p]    = 1;
         c->prelease[p] = release;
         return p;
      }
   return MXW_PT;
}

/* ---- scalars ---- */

static mxw_comp comp_reg(unsigned reg)
{
   mxw_comp v;
   memset(&v, 0, sizeof(v));
   v.kind = MXW_C_REG;
   v.reg  = (uint8_t)reg;
   return v;
}

static mxw_comp comp_imm(uint32_t bits)
{
   mxw_comp v;
   memset(&v, 0, sizeof(v));
   v.kind = MXW_C_IMM;
   v.bits = bits;
   return v;
}

static mxw_comp comp_pred(unsigned pred, unsigned inv)
{
   mxw_comp v;
   memset(&v, 0, sizeof(v));
   v.kind = MXW_C_PRED;
   v.reg  = (uint8_t)pred;
   v.neg  = (uint8_t)inv;
   return v;
}

/* a constant of no value: the register that reads zero */
static mxw_comp plain(mxw_comp v)
{
   if (v.kind == MXW_C_IMM)
   {
      if (v.absolute)
         v.bits &= 0x7fffffffu;
      if (v.neg)
         v.bits ^= 0x80000000u;
      v.neg = v.absolute = 0;
      if (v.bits == 0)
         return comp_reg(MXW_RZ);
   }
   return v;
}

static int fits_float(uint32_t bits) { return !(bits & 0xfffu); }
static int fits_int(uint32_t bits) { return (bits & 0xfff80000u) == 0 || (bits & 0xfff80000u) == 0xfff80000u; }

/* the second operand of an instruction with three encodings: a register,
 * a constant buffer's word or twenty bits of immediate. A long immediate
 * and a predicate are made registers before. */
static mxw_ins *begin_b(mxw_ctx *c, uint32_t reg_hi, uint32_t cb_hi, uint32_t imm_hi,
      const mxw_comp *b, int is_float, unsigned cls)
{
   mxw_ins *i;
   if (b->kind == MXW_C_CB)
   {
      i = begin(c, cb_hi, cls);
      field(i, 0x22, 5, b->reg);
      field(i, 0x14, 14, b->bits >> 2);
   }
   else if (b->kind == MXW_C_IMM)
   {
      uint32_t v = is_float ? b->bits >> 12 : b->bits;
      i = begin(c, imm_hi, cls);
      field(i, 0x14, 19, v);
      field(i, 56, 1, v >> 19);
   }
   else
   {
      i = begin(c, reg_hi, cls);
      gpr(i, 0x14, b->reg, 1);
   }
   return i;
}

#define MXW_FORMS(h) (h), (h) - 0x10000000u, (h) - 0x24000000u

/* @v into register @reg, by the guard given (MXW_PT, 0: always) */
static void mov(mxw_ctx *c, unsigned reg, mxw_comp v, unsigned pred, unsigned inv)
{
   mxw_ins *i;
   v = plain(v);
   if (v.kind == MXW_C_PRED)
   {
      /* SEL: every bit, or none */
      mxw_comp ones = comp_imm(0xffffffffu);
      i = begin_b(c, MXW_FORMS(0x5ca00000u), &ones, 0, MXW_FIXED);
      gpr(i, 0x08, MXW_RZ, 0);
      pred_src(i, 0x27, v.reg);
      field(i, 0x2a, 1, !v.neg);
   }
   else if (v.kind == MXW_C_IMM)
   {
      i = begin(c, 0x01000000u, MXW_FIXED);
      field(i, 0x14, 32, v.bits);
      field(i, 0x0c, 4, 0xf);
   }
   else if (v.neg || v.absolute)
   {
      /* FADD v + -0 */
      i = begin(c, v.kind == MXW_C_CB ? 0x4c580000u : 0x5c580000u, MXW_FIXED);
      if (v.kind == MXW_C_CB)
      {
         field(i, 0x22, 5, v.reg);
         field(i, 0x14, 14, v.bits >> 2);
      }
      else
         gpr(i, 0x14, v.reg, 1);
      field(i, 0x31, 1, v.absolute);
      field(i, 0x2d, 1, v.neg);
      field(i, 0x30, 1, 1);
      gpr(i, 0x08, MXW_RZ, 0);
   }
   else if (v.kind == MXW_C_CB)
   {
      i = begin(c, 0x4c980000u, MXW_FIXED);
      field(i, 0x22, 5, v.reg);
      field(i, 0x14, 14, v.bits >> 2);
      field(i, 0x27, 4, 0xf);
   }
   else if (v.kind == MXW_C_REG)
   {
      if (v.reg == reg)
         return;
      i = begin(c, 0x5c980000u, MXW_FIXED);
      gpr(i, 0x14, v.reg, 1);
      field(i, 0x27, 4, 0xf);
   }
   else
   {
      MXW_FAIL(c);
      return;
   }
   dst(i, reg, 1);
   if (pred != MXW_PT)
   {
      guard(i, pred, inv);
      /* where the guard is off, the register keeps what it had */
      if (i->nsrcs < 4)
      {
         i->src[i->nsrcs]    = (uint8_t)reg;
         i->nsrc[i->nsrcs++] = 1;
      }
   }
}

/* the scalar in a register for this instruction, its sign kept apart
 * where @mods says the instruction can take it */
static mxw_comp in_reg(mxw_ctx *c, mxw_comp v, int mods)
{
   unsigned r;
   v = plain(v);
   if (v.kind == MXW_C_REG && ((!v.neg && !v.absolute) || mods))
      return v;
   r = scratch_reg(c);
   if (mods && v.kind == MXW_C_CB)
   {
      mxw_comp w = v, m = comp_reg(r);
      w.neg = w.absolute = 0;
      mov(c, r, w, MXW_PT, 0);
      m.neg = v.neg;
      m.absolute = v.absolute;
      return m;
   }
   mov(c, r, v, MXW_PT, 0);
   return comp_reg(r);
}

/* as a second operand */
static mxw_comp as_b(mxw_ctx *c, mxw_comp v, int is_float)
{
   v = plain(v);
   if (v.kind == MXW_C_PRED || (v.kind == MXW_C_IMM && !(is_float ? fits_float(v.bits) : fits_int(v.bits))))
      return in_reg(c, v, 0);
   return v;
}

static int is_reg(const mxw_comp *v) { return v->kind == MXW_C_REG; }

/* a predicate holding a boolean scalar; @tmp the one to use for this
 * instruction where it is in a register */
static mxw_comp in_pred(mxw_ctx *c, mxw_comp v, unsigned tmp)
{
   mxw_ins *i;
   if (v.kind == MXW_C_PRED)
      return v;
   v = in_reg(c, v, 0);
   i = begin(c, 0x5b600000u, MXW_FIXED); /* ISETP.NE v, RZ */
   gpr(i, 0x14, MXW_RZ, 0);
   pred_src(i, 0x27, MXW_PT);
   field(i, 0x31, 3, 5);
   gpr(i, 0x08, v.reg, 1);
   pred_dst(i, tmp);
   return comp_pred(tmp, 0);
}

/* ---- arithmetic: @d a register ---- */

static void fadd(mxw_ctx *c, unsigned d, mxw_comp a, mxw_comp b, int sat)
{
   mxw_ins *i;
   a = plain(a);
   b = plain(b);
   if (!is_reg(&a) && is_reg(&b))
   {
      mxw_comp t = a;
      a = b;
      b = t;
   }
   a = in_reg(c, a, 1);
   if (b.kind == MXW_C_IMM && !fits_float(b.bits) && !sat)
   {
      i = begin(c, 0x08000000u, MXW_FIXED); /* FADD32I */
      field(i, 0x14, 32, b.bits);
      field(i, 0x38, 1, a.neg);
      field(i, 0x36, 1, a.absolute);
      field(i, 0x37, 1, 1);
   }
   else
   {
      b = as_b(c, b, 1);
      i = begin_b(c, MXW_FORMS(0x5c580000u), &b, 1, MXW_FIXED);
      field(i, 0x32, 1, (uint32_t)sat);
      field(i, 0x31, 1, b.absolute);
      field(i, 0x30, 1, a.neg);
      field(i, 0x2e, 1, a.absolute);
      field(i, 0x2d, 1, b.neg);
      field(i, 0x2c, 1, 1);
   }
   gpr(i, 0x08, a.reg, 1);
   dst(i, d, 1);
}

/* its operand's absolute value is not one FMUL and FFMA can take */
static mxw_comp no_abs(mxw_ctx *c, mxw_comp v)
{
   v = plain(v);
   return v.absolute ? in_reg(c, v, 0) : v;
}

static void fmul(mxw_ctx *c, unsigned d, mxw_comp a, mxw_comp b)
{
   mxw_ins *i;
   a = no_abs(c, a);
   b = no_abs(c, b);
   if (!is_reg(&a) && is_reg(&b))
   {
      mxw_comp t = a;
      a = b;
      b = t;
   }
   a = in_reg(c, a, 1);
   if (b.kind == MXW_C_IMM && !fits_float(b.bits))
   {
      i = begin(c, 0x1e000000u, MXW_FIXED); /* FMUL32I */
      field(i, 0x14, 32, b.bits ^ (a.neg ? 0x80000000u : 0u));
      field(i, 0x35, 2, 1);
   }
   else
   {
      i = begin_b(c, MXW_FORMS(0x5c680000u), &b, 1, MXW_FIXED);
      field(i, 0x30, 1, a.neg ^ b.neg);
      field(i, 0x2c, 2, 1);
   }
   gpr(i, 0x08, a.reg, 1);
   dst(i, d, 1);
   c->muls[d].at = 0;
   if (d != MXW_RZ && (b.kind != MXW_C_IMM || fits_float(b.bits)) && a.reg != d && !(is_reg(&b) && b.reg == d))
   {
      c->muls[d].at = c->n_ins;
      c->muls[d].a  = a;
      c->muls[d].b  = b;
   }
}

/* a * b + e */
static void ffma(mxw_ctx *c, unsigned d, mxw_comp a, mxw_comp b, mxw_comp e)
{
   mxw_ins *i;
   a = no_abs(c, a);
   b = no_abs(c, b);
   e = no_abs(c, e);
   if (!is_reg(&a) && is_reg(&b))
   {
      mxw_comp t = a;
      a = b;
      b = t;
   }
   a = in_reg(c, a, 1);
   b = as_b(c, b, 1);
   if (e.kind == MXW_C_CB && is_reg(&b))
   {
      i = begin(c, 0x51800000u, MXW_FIXED);
      gpr(i, 0x27, b.reg, 1);
      field(i, 0x22, 5, e.reg);
      field(i, 0x14, 14, e.bits >> 2);
   }
   else
   {
      e = in_reg(c, e, 1);
      i = begin_b(c, 0x59800000u, 0x49800000u, 0x32800000u, &b, 1, MXW_FIXED);
      gpr(i, 0x27, e.reg, 1);
   }
   field(i, 0x31, 1, e.neg);
   field(i, 0x30, 1, a.neg ^ b.neg);
   field(i, 0x35, 2, 1);
   gpr(i, 0x08, a.reg, 1);
   dst(i, d, 1);
}

#define MXW_FUSE_REACH 256u

static int reads_reg(const mxw_ins *i, unsigned reg)
{
   unsigned k;
   for (k = 0; k < i->nsrcs; k++)
      if (reg >= i->src[k] && reg < (unsigned)i->src[k] + i->nsrc[k])
         return 1;
   return 0;
}

static int writes_reg(const mxw_ins *i, unsigned reg) { return reg >= i->def && reg < (unsigned)i->def + i->ndef; }

/* @m + @e as one instruction where @m is a product nothing else reads and
 * what it was made of is still where it was: the product is then never
 * made. 0 where it cannot be. */
static int fuse(mxw_ctx *c, uint32_t id, mxw_comp m, mxw_comp e)
{
   mxw_mul *p;
   uint32_t i;
   mxw_comp a, b;
   unsigned d;
   if (m.kind != MXW_C_REG || m.absolute || e.absolute || m.reg == MXW_RZ)
      return -1;
   /* (the register's own time: what is added may be a view of a value that is
    * read on) */
   if (c->release[m.reg] > c->index)
      return -1;
   p = &c->muls[m.reg];
   if (!p->at || p->at > c->n_ins || c->n_ins - p->at > MXW_FUSE_REACH || (e.kind == MXW_C_REG && e.reg == m.reg))
      return -1;
   a = p->a;
   b = p->b;
   e = plain(e);
   if (b.kind != MXW_C_REG && !is_reg(&e))
      return -1;
   for (i = p->at; i < c->n_ins; i++)
   {
      const mxw_ins *x = &c->ins[i];
      if (x->cls == MXW_FLOW || reads_reg(x, m.reg) || writes_reg(x, m.reg) || writes_reg(x, a.reg)
            || (b.kind == MXW_C_REG && writes_reg(x, b.reg)))
         return -1;
   }
   c->ins[p->at - 1].cls   = MXW_GONE;
   c->ins[p->at - 1].ndef  = 0;
   c->ins[p->at - 1].nsrcs = 0;
   p->at = 0;
   /* its operands' registers may have been given back: kept for this */
   if (a.reg != MXW_RZ && !c->busy[a.reg])
   {
      c->busy[a.reg]    = 1;
      c->release[a.reg] = c->index;
   }
   if (b.kind == MXW_C_REG && b.reg != MXW_RZ && !c->busy[b.reg])
   {
      c->busy[b.reg]    = 1;
      c->release[b.reg] = c->index;
   }
   d = new_regs(c, 1, 1, c->live[id]);
   a.neg ^= m.neg;
   ffma(c, d, a, b, e);
   return (int)d;
}

static void fminmax(mxw_ctx *c, unsigned d, mxw_comp a, mxw_comp b, int is_max)
{
   mxw_ins *i;
   a = plain(a);
   b = plain(b);
   if (!is_reg(&a) && is_reg(&b))
   {
      mxw_comp t = a;
      a = b;
      b = t;
   }
   a = in_reg(c, a, 1);
   b = as_b(c, b, 1);
   i = begin_b(c, MXW_FORMS(0x5c600000u), &b, 1, MXW_FIXED);
   field(i, 0x2a, 1, (uint32_t)is_max);
   pred_src(i, 0x27, MXW_PT);
   field(i, 0x31, 1, b.absolute);
   field(i, 0x30, 1, a.neg);
   field(i, 0x2e, 1, a.absolute);
   field(i, 0x2d, 1, b.neg);
   field(i, 0x2c, 1, 1);
   gpr(i, 0x08, a.reg, 1);
   dst(i, d, 1);
}

/* the conditions as the instructions number them; NEU is true of a NaN */
enum { MXW_LT = 1, MXW_EQ = 2, MXW_LE = 3, MXW_GT = 4, MXW_NE = 5, MXW_GE = 6, MXW_NEU = 13 };

static unsigned swapped(unsigned cond)
{
   switch (cond)
   {
      case MXW_LT: return MXW_GT;
      case MXW_LE: return MXW_GE;
      case MXW_GT: return MXW_LT;
      case MXW_GE: return MXW_LE;
      default: break;
   }
   return cond;
}

/* one or zero, as a float */
static void fset(mxw_ctx *c, unsigned d, unsigned cond, mxw_comp a, mxw_comp b)
{
   mxw_ins *i;
   a = plain(a);
   b = plain(b);
   if (!is_reg(&a) && is_reg(&b))
   {
      mxw_comp t = a;
      a = b;
      b = t;
      cond = swapped(cond);
   }
   a = in_reg(c, a, 1);
   b = as_b(c, b, 1);
   i = begin_b(c, 0x58000000u, 0x48000000u, 0x30000000u, &b, 1, MXW_FIXED);
   pred_src(i, 0x27, MXW_PT);
   field(i, 0x37, 1, 1);
   field(i, 0x36, 1, a.absolute);
   field(i, 0x35, 1, b.neg);
   field(i, 0x34, 1, 1);
   field(i, 0x30, 4, cond);
   field(i, 0x2c, 1, b.absolute);
   field(i, 0x2b, 1, a.neg);
   gpr(i, 0x08, a.reg, 1);
   dst(i, d, 1);
}

static void setp(mxw_ctx *c, unsigned pred, unsigned cond, mxw_comp a, mxw_comp b, int is_float)
{
   mxw_ins *i;
   a = plain(a);
   b = plain(b);
   if (!is_reg(&a) && is_reg(&b))
   {
      mxw_comp t = a;
      a = b;
      b = t;
      cond = swapped(cond);
   }
   a = in_reg(c, a, is_float);
   b = as_b(c, b, is_float);
   if (is_float)
   {
      i = begin_b(c, 0x5bb00000u, 0x4bb00000u, 0x36b00000u, &b, 1, MXW_FIXED);
      field(i, 0x30, 4, cond);
      field(i, 0x2f, 1, 1);
      field(i, 0x2c, 1, b.absolute);
      field(i, 0x2b, 1, a.neg);
      field(i, 0x07, 1, a.absolute);
      field(i, 0x06, 1, b.neg);
   }
   else
   {
      i = begin_b(c, 0x5b600000u, 0x4b600000u, 0x36600000u, &b, 0, MXW_FIXED);
      field(i, 0x31, 3, cond);
      field(i, 0x30, 1, 1);
   }
   pred_src(i, 0x27, MXW_PT);
   gpr(i, 0x08, a.reg, 1);
   pred_dst(i, pred);
}

/* the reciprocal and the like: MUFU, of a register alone */
enum { MXW_SIN = 1, MXW_EX2 = 2, MXW_LG2 = 3, MXW_RCP = 4 };

static void mufu(mxw_ctx *c, unsigned d, unsigned func, mxw_comp a)
{
   mxw_ins *i;
   a = in_reg(c, a, 1);
   if (func == MXW_SIN || func == MXW_EX2)
   {
      /* its argument's range is reduced first */
      unsigned t = scratch_reg(c);
      i = begin(c, 0x5c900000u, MXW_FIXED); /* RRO */
      gpr(i, 0x14, a.reg, 1);
      field(i, 0x31, 1, a.absolute);
      field(i, 0x2d, 1, a.neg);
      field(i, 0x27, 1, func == MXW_EX2);
      dst(i, t, 1);
      a = comp_reg(t);
   }
   i = begin(c, 0x50800000u, MXW_VARIABLE);
   field(i, 0x30, 1, a.neg);
   field(i, 0x2e, 1, a.absolute);
   field(i, 0x14, 4, func);
   gpr(i, 0x08, a.reg, 1);
   dst(i, d, 1);
}

static void ffloor(mxw_ctx *c, unsigned d, mxw_comp a)
{
   mxw_ins *i;
   a = in_reg(c, a, 1);
   i = begin(c, 0x5ca80000u, MXW_VARIABLE); /* F2F.FLOOR */
   gpr(i, 0x14, a.reg, 1);
   field(i, 0x31, 1, a.absolute);
   field(i, 0x2d, 1, a.neg);
   field(i, 0x2c, 1, 1);
   field(i, 0x2a, 1, 1);
   field(i, 0x27, 2, 1);
   field(i, 0x0a, 2, 2);
   field(i, 0x08, 2, 2);
   dst(i, d, 1);
}

static void to_int(mxw_ctx *c, unsigned d, mxw_comp a)
{
   mxw_ins *i;
   a = in_reg(c, a, 1);
   i = begin(c, 0x5cb00000u, MXW_VARIABLE); /* F2I.TRUNC.S32 */
   gpr(i, 0x14, a.reg, 1);
   field(i, 0x31, 1, a.absolute);
   field(i, 0x2d, 1, a.neg);
   field(i, 0x2c, 1, 1);
   field(i, 0x27, 2, 3);
   field(i, 0x0c, 1, 1);
   field(i, 0x0a, 2, 2);
   field(i, 0x08, 2, 2);
   dst(i, d, 1);
}

static void to_float(mxw_ctx *c, unsigned d, mxw_comp a)
{
   mxw_ins *i;
   a = plain(a);
   if (a.kind != MXW_C_CB)
      a = in_reg(c, a, 0);
   i = begin_b(c, MXW_FORMS(0x5cb80000u), &a, 0, MXW_VARIABLE); /* I2F.S32 */
   field(i, 0x0d, 1, 1);
   field(i, 0x0a, 2, 2);
   field(i, 0x08, 2, 2);
   dst(i, d, 1);
}

static void iadd(mxw_ctx *c, unsigned d, mxw_comp a, mxw_comp b, int neg_a, int neg_b)
{
   mxw_ins *i;
   a = plain(a);
   b = plain(b);
   if (!is_reg(&a) && is_reg(&b))
   {
      mxw_comp t = a;
      int n = neg_a;
      a = b;
      b = t;
      neg_a = neg_b;
      neg_b = n;
   }
   if (b.kind == MXW_C_IMM && neg_b)
   {
      b.bits = 0u - b.bits;
      neg_b  = 0;
   }
   a = in_reg(c, a, 0);
   b = as_b(c, b, 0);
   i = begin_b(c, MXW_FORMS(0x5c100000u), &b, 0, MXW_FIXED);
   field(i, 0x31, 1, (uint32_t)neg_a);
   field(i, 0x30, 1, (uint32_t)neg_b);
   gpr(i, 0x08, a.reg, 1);
   dst(i, d, 1);
}

static void imul(mxw_ctx *c, unsigned d, mxw_comp a, mxw_comp b)
{
   mxw_ins *i;
   a = plain(a);
   b = plain(b);
   if (!is_reg(&a) && is_reg(&b))
   {
      mxw_comp t = a;
      a = b;
      b = t;
   }
   a = in_reg(c, a, 0);
   b = as_b(c, b, 0);
   i = begin_b(c, MXW_FORMS(0x5c380000u), &b, 0, MXW_VARIABLE);
   field(i, 0x29, 1, 1);
   field(i, 0x28, 1, 1);
   gpr(i, 0x08, a.reg, 1);
   dst(i, d, 1);
}

/* 0 and, 1 or, 2 exclusive or */
static void lop(mxw_ctx *c, unsigned d, unsigned op, mxw_comp a, mxw_comp b)
{
   mxw_ins *i;
   a = plain(a);
   b = plain(b);
   if (!is_reg(&a) && is_reg(&b))
   {
      mxw_comp t = a;
      a = b;
      b = t;
   }
   a = in_reg(c, a, 0);
   if (b.kind == MXW_C_IMM && !fits_int(b.bits))
   {
      i = begin(c, 0x04000000u, MXW_FIXED); /* LOP32I */
      field(i, 0x35, 2, op);
      field(i, 0x14, 32, b.bits);
   }
   else
   {
      b = as_b(c, b, 0);
      i = begin_b(c, MXW_FORMS(0x5c400000u), &b, 0, MXW_FIXED);
      field(i, 0x30, 3, MXW_PT);
      field(i, 0x29, 2, op);
   }
   gpr(i, 0x08, a.reg, 1);
   dst(i, d, 1);
}

/* right, the sign kept, or left */
static void shift(mxw_ctx *c, unsigned d, mxw_comp a, mxw_comp b, int left)
{
   mxw_ins *i;
   a = in_reg(c, a, 0);
   b = as_b(c, b, 0);
   if (left)
      i = begin_b(c, MXW_FORMS(0x5c480000u), &b, 0, MXW_FIXED);
   else
   {
      i = begin_b(c, MXW_FORMS(0x5c280000u), &b, 0, MXW_FIXED);
      field(i, 0x30, 1, 1);
   }
   gpr(i, 0x08, a.reg, 1);
   dst(i, d, 1);
}

static void select_(mxw_ctx *c, unsigned d, mxw_comp p, mxw_comp a, mxw_comp b)
{
   mxw_ins *i;
   a = plain(a);
   b = plain(b);
   if (!is_reg(&a) && is_reg(&b))
   {
      mxw_comp t = a;
      a = b;
      b = t;
      p.neg ^= 1;
   }
   a = in_reg(c, a, 0);
   if (b.neg || b.absolute)
      b = in_reg(c, b, 0);
   /* an immediate's bits, whatever they are of */
   b = as_b(c, b, 0);
   i = begin_b(c, MXW_FORMS(0x5ca00000u), &b, 0, MXW_FIXED);
   field(i, 0x2a, 1, p.neg);
   pred_src(i, 0x27, p.reg);
   gpr(i, 0x08, a.reg, 1);
   dst(i, d, 1);
}

/* 0 and, 1 or: of two predicates */
static void psetp(mxw_ctx *c, unsigned pred, unsigned op, mxw_comp a, mxw_comp b)
{
   mxw_ins *i = begin(c, 0x50900000u, MXW_FIXED);
   pred_src(i, 0x0c, a.reg);
   field(i, 0x0f, 1, a.neg);
   field(i, 0x18, 2, op);
   pred_src(i, 0x1d, b.reg);
   field(i, 0x20, 1, b.neg);
   pred_src(i, 0x27, MXW_PT);
   pred_dst(i, pred);
}

/* the next pixel's value less this one's, along x or up the rows, for the
 * four pixels of a quad alike */
static void derivative(mxw_ctx *c, unsigned d, mxw_comp a, int along_y)
{
   mxw_ins *i;
   unsigned t = scratch_reg(c);
   a = in_reg(c, a, 0);
   i = begin(c, 0xef100000u, MXW_VARIABLE); /* SHFL.BFLY: the pixel across */
   field(i, 0x14, 5, along_y ? 2 : 1);
   field(i, 0x22, 13, 0x1c03);
   field(i, 0x30, 3, MXW_PT);
   field(i, 0x1e, 2, 3);
   field(i, 0x1c, 2, 3);
   gpr(i, 0x08, a.reg, 1);
   dst(i, t, 1);
   i = begin(c, 0x50f80000u, MXW_FIXED); /* FSWZADD */
   field(i, 0x1c, 8, along_y ? 0xa5 : 0x99);
   field(i, 0x26, 1, 0);
   gpr(i, 0x14, a.reg, 1);
   gpr(i, 0x08, t, 1);
   dst(i, d, 1);
}

/* ---- values ---- */

static mxw_val *new_val(mxw_ctx *c, uint32_t id, unsigned n)
{
   mxw_val *v = &c->val[id];
   memset(v, 0, sizeof(*v));
   v->n     = (uint8_t)n;
   v->block = c->block;
   return v;
}

/* registers of its own for result @id */
static mxw_val *result(mxw_ctx *c, uint32_t id, unsigned n)
{
   mxw_val *v = new_val(c, id, n);
   unsigned k;
   for (k = 0; k < n; k++)
      v->c[k] = comp_reg(new_regs(c, 1, 1, c->live[id]));
   return v;
}

/* and in a row, as fetches and loads write them */
static unsigned result_row(mxw_ctx *c, uint32_t id, unsigned n, unsigned row)
{
   mxw_val *v = new_val(c, id, n);
   unsigned k, r = new_regs(c, row, align_of(row), c->live[id]);
   for (k = 0; k < n; k++)
      v->c[k] = comp_reg(r + k);
   for (k = n; k < row; k++)
      c->release[r + k] = c->index;
   return r;
}

static const mxw_val *get(mxw_ctx *c, uint32_t id)
{
   const spvp_id *s = &c->p.ids[id];
   mxw_val *v = &c->val[id];
   unsigned k;
   if (v->n || v->is_image)
      return v;
   if (s->kind == SPVP_CONSTANT || s->kind == SPVP_CONSTANT_COMPOSITE)
   {
      new_val(c, id, s->comps);
      v->block = 0xffffffffu;
      for (k = 0; k < s->comps; k++)
         v->c[k] = comp_imm(s->kind == SPVP_CONSTANT ? s->a : c->p.ids[c->p.w[s->first_word + 3 + k]].a);
      return v;
   }
   MXW_FAIL(c);
   new_val(c, id, 1);
   v->c[0] = comp_reg(MXW_RZ);
   return v;
}

/* lane @k of a value, a scalar in every lane. A word of a constant buffer
 * read as a first operand would be fetched again by each instruction that
 * does: @keep it in a register from here on, where the block that made the
 * value is the one it is read in, so that everything after has it. */
static mxw_comp lane(mxw_ctx *c, uint32_t id, unsigned k)
{
   const mxw_val *v = get(c, id);
   return v->c[k < v->n ? k : 0];
}

static mxw_comp lane_kept(mxw_ctx *c, uint32_t id, unsigned k)
{
   mxw_val *v;
   get(c, id);
   v = &c->val[id];
   if (k >= v->n)
      k = 0;
   if (v->c[k].kind == MXW_C_CB && v->block == c->block && c->live[id] > c->index)
   {
      mxw_comp w = v->c[k];
      unsigned r = new_regs(c, 1, 1, c->live[id]);
      w.neg = w.absolute = 0;
      mov(c, r, w, MXW_PT, 0);
      v->c[k].kind = MXW_C_REG;
      v->c[k].reg  = (uint8_t)r;
      v->c[k].bits = 0;
   }
   return v->c[k];
}

/* the lanes of two operands, one of them in a register: where neither is,
 * the first one kept in one */
static void lanes2(mxw_ctx *c, uint32_t ia, uint32_t ib, unsigned k, mxw_comp *a, mxw_comp *b)
{
   *a = plain(lane(c, ia, k));
   *b = plain(lane(c, ib, k));
   if (!is_reg(a) && !is_reg(b))
   {
      if (a->kind == MXW_C_CB)
         *a = lane_kept(c, ia, k);
      else if (b->kind == MXW_C_CB)
         *b = lane_kept(c, ib, k);
   }
}

/* @n scalars in registers in a row, for an instruction that reads them so */
static unsigned in_row(mxw_ctx *c, const mxw_comp *v, unsigned n)
{
   unsigned k, r, al = align_of(n);
   for (k = 0; k < n; k++)
      if (v[k].kind != MXW_C_REG || v[k].neg || v[k].absolute || v[k].reg == MXW_RZ || v[k].reg != v[0].reg + k)
         break;
   if (k == n && v[0].reg % al == 0)
      return v[0].reg;
   r = new_regs(c, n, al, c->index);
   for (k = 0; k < n; k++)
      mov(c, r + k, v[k], MXW_PT, 0);
   return r;
}

/* a boolean result, made by @p: kept as the predicate, or, with all of
 * those taken, as a register */
static unsigned bool_begin(mxw_ctx *c, uint32_t id)
{
   unsigned p = new_pred(c, c->live[id]);
   return p == MXW_PT ? 6u : p;
}

static mxw_comp bool_end(mxw_ctx *c, uint32_t id, unsigned p)
{
   if (p < MXW_PREDS)
      return comp_pred(p, 0);
   {
      unsigned r = new_regs(c, 1, 1, c->live[id]);
      mov(c, r, comp_pred(p, 0), MXW_PT, 0);
      return comp_reg(r);
   }
}

/* ---- operations ---- */

enum { MXW_OP_ADD = 0, MXW_OP_SUB, MXW_OP_MUL, MXW_OP_IADD, MXW_OP_ISUB, MXW_OP_IMUL, MXW_OP_AND, MXW_OP_OR,
   MXW_OP_SHR, MXW_OP_MIN, MXW_OP_MAX };

/* Whether a lane after the @k-th of the @n reads @m's register too: one value
 * spread over them, which none may fuse away from the rest */
static int read_again(mxw_ctx *c, uint32_t ia, uint32_t ib, unsigned k, unsigned n, const mxw_comp *m)
{
   while (++k < n)
   {
      const mxw_comp a = lane(c, ia, k), b = lane(c, ib, k);
      if ((a.kind == MXW_C_REG && a.reg == m->reg) || (b.kind == MXW_C_REG && b.reg == m->reg))
         return 1;
   }
   return 0;
}

static void binary(mxw_ctx *c, uint32_t id, unsigned op, uint32_t ia, uint32_t ib)
{
   unsigned k, n = c->p.ids[id].comps;
   mxw_comp r[4];
   for (k = 0; k < n; k++)
   {
      mxw_comp a, b;
      unsigned d;
      lanes2(c, ia, ib, k, &a, &b);
      if (op == MXW_OP_ADD || op == MXW_OP_SUB)
      {
         int f = -1;
         if (op == MXW_OP_SUB)
            b.neg ^= 1;
         if (!read_again(c, ia, ib, k, n, &a))
            f = fuse(c, id, a, b);
         if (f < 0 && !read_again(c, ia, ib, k, n, &b))
            f = fuse(c, id, b, a);
         if (f < 0)
         {
            f = (int)new_regs(c, 1, 1, c->live[id]);
            fadd(c, (unsigned)f, a, b, 0);
         }
         r[k] = comp_reg((unsigned)f);
         continue;
      }
      d = new_regs(c, 1, 1, c->live[id]);
      switch (op)
      {
         case MXW_OP_MUL:  fmul(c, d, a, b); break;
         case MXW_OP_IADD: iadd(c, d, a, b, 0, 0); break;
         case MXW_OP_ISUB: iadd(c, d, a, b, 0, 1); break;
         case MXW_OP_IMUL: imul(c, d, a, b); break;
         case MXW_OP_AND:  lop(c, d, 0, a, b); break;
         case MXW_OP_OR:   lop(c, d, 1, a, b); break;
         case MXW_OP_SHR:  shift(c, d, a, b, 0); break;
         case MXW_OP_MIN:  fminmax(c, d, a, b, 0); break;
         default:          fminmax(c, d, a, b, 1); break;
      }
      r[k] = comp_reg(d);
   }
   new_val(c, id, n);
   memcpy(c->val[id].c, r, n * sizeof(r[0]));
}

static void compare(mxw_ctx *c, uint32_t id, unsigned cond, uint32_t ia, uint32_t ib, int is_float)
{
   unsigned k, n = c->p.ids[id].comps;
   mxw_comp r[4];
   for (k = 0; k < n; k++)
   {
      mxw_comp a, b;
      unsigned p;
      lanes2(c, ia, ib, k, &a, &b);
      p = bool_begin(c, id);
      setp(c, p, cond, a, b, is_float);
      r[k] = bool_end(c, id, p);
   }
   new_val(c, id, n);
   memcpy(c->val[id].c, r, n * sizeof(r[0]));
}

static void logical(mxw_ctx *c, uint32_t id, unsigned op, uint32_t ia, uint32_t ib)
{
   unsigned k, n = c->p.ids[id].comps;
   mxw_comp r[4];
   for (k = 0; k < n; k++)
   {
      mxw_comp a = in_pred(c, lane(c, ia, k), 5);
      mxw_comp b = in_pred(c, lane(c, ib, k), 6);
      unsigned p = bool_begin(c, id);
      psetp(c, p, op, a, b);
      r[k] = bool_end(c, id, p);
   }
   new_val(c, id, n);
   memcpy(c->val[id].c, r, n * sizeof(r[0]));
}

/* a / b */
static void divide(mxw_ctx *c, uint32_t id, uint32_t ia, uint32_t ib)
{
   unsigned k, n = c->p.ids[id].comps, nb = get(c, ib)->n;
   unsigned one = 0;
   mxw_val *v;
   mxw_comp a[4], b[4];
   for (k = 0; k < n; k++)
   {
      a[k] = lane(c, ia, k);
      b[k] = plain(lane(c, ib, k));
   }
   v = result(c, id, n);
   for (k = 0; k < n; k++)
   {
      if (!k || nb > 1)
      {
         one = scratch_reg(c);
         mufu(c, one, MXW_RCP, b[k]);
      }
      fmul(c, v->c[k].reg, a[k], comp_reg(one));
   }
}

/* Integers divided through floats: exact while they are below 2^22, which
 * a texel's coordinate, a depth of the N64's and a pixel's noise are. The
 * quotient is one off at most, which the remainder tells. */
static void divide_int(mxw_ctx *c, uint32_t id, uint32_t ia, uint32_t ib, int rem)
{
   unsigned k, n = c->p.ids[id].comps;
   mxw_val *v;
   mxw_comp a[4], b[4];
   for (k = 0; k < n; k++)
   {
      a[k] = in_reg(c, lane(c, ia, k), 0);
      b[k] = in_reg(c, lane(c, ib, k), 0);
   }
   v = result(c, id, n);
   for (k = 0; k < n; k++)
   {
      unsigned fa = scratch_reg(c), fb = scratch_reg(c), q = scratch_reg(c), r = scratch_reg(c);
      unsigned t = scratch_reg(c), ub = scratch_reg(c), ua = scratch_reg(c);
      unsigned d = v->c[k].reg;
      mxw_comp cfa, cfb, less, more;
      to_float(c, fa, a[k]);
      to_float(c, fb, b[k]);
      cfa = comp_reg(fa);
      cfb = comp_reg(fb);
      cfa.absolute = cfb.absolute = 1;
      mufu(c, t, MXW_RCP, cfb);
      fmul(c, t, cfa, comp_reg(t));
      to_int(c, q, comp_reg(t));
      /* both without their signs */
      setp(c, 5, MXW_LT, a[k], comp_imm(0), 0);
      iadd(c, ua, comp_imm(0), a[k], 0, 1);
      select_(c, ua, comp_pred(5, 0), comp_reg(ua), a[k]);
      setp(c, 5, MXW_LT, b[k], comp_imm(0), 0);
      iadd(c, ub, comp_imm(0), b[k], 0, 1);
      select_(c, ub, comp_pred(5, 0), comp_reg(ub), b[k]);
      imul(c, t, comp_reg(q), comp_reg(ub));
      iadd(c, r, comp_reg(ua), comp_reg(t), 0, 1);
      less = comp_pred(5, 0);
      more = comp_pred(6, 0);
      setp(c, 5, MXW_LT, comp_reg(r), comp_imm(0), 0);
      setp(c, 6, MXW_GE, comp_reg(r), comp_reg(ub), 0);
      if (rem)
      {
         iadd(c, t, comp_reg(r), comp_reg(ub), 0, 0);
         select_(c, t, less, comp_reg(t), comp_reg(r));
         iadd(c, q, comp_reg(r), comp_reg(ub), 0, 1);
         select_(c, r, more, comp_reg(q), comp_reg(t));
         /* the remainder takes the dividend's sign */
         setp(c, 5, MXW_LT, a[k], comp_imm(0), 0);
      }
      else
      {
         iadd(c, t, comp_reg(q), comp_imm(0xffffffffu), 0, 0);
         select_(c, t, less, comp_reg(t), comp_reg(q));
         iadd(c, q, comp_reg(q), comp_imm(1), 0, 0);
         select_(c, r, more, comp_reg(q), comp_reg(t));
         lop(c, t, 2, a[k], b[k]);
         setp(c, 5, MXW_LT, comp_reg(t), comp_imm(0), 0);
      }
      iadd(c, t, comp_imm(0), comp_reg(r), 0, 1);
      select_(c, d, comp_pred(5, 0), comp_reg(t), comp_reg(r));
   }
}

static int is_const(const mxw_comp *v, uint32_t bits) { return v->kind == MXW_C_IMM && !v->neg && !v->absolute && v->bits == bits; }

/* GLSL.std.450 */
static void ext_inst(mxw_ctx *c, uint32_t id, const uint32_t *w)
{
   unsigned k, n = c->p.ids[id].comps;
   uint32_t inst = w[4];
   mxw_val *v;
   mxw_comp a[4], b[4], e[4];
   const mxw_comp one = comp_imm(0x3f800000u), zero = comp_reg(MXW_RZ);

   if (inst == 37 || inst == 40) /* FMin, FMax */
   {
      binary(c, id, inst == 37 ? MXW_OP_MIN : MXW_OP_MAX, w[5], w[6]);
      return;
   }
   for (k = 0; k < n; k++)
   {
      a[k] = lane(c, w[5], k);
      if (inst == 26 || inst == 43 || inst == 46 || inst == 48)
         b[k] = lane(c, w[6], k);
      if (inst == 43 || inst == 46)
         e[k] = lane(c, w[7], k);
   }
   if (inst == 4) /* FAbs: a view */
   {
      new_val(c, id, n);
      for (k = 0; k < n; k++)
      {
         c->val[id].c[k] = a[k];
         c->val[id].c[k].neg = 0;
         c->val[id].c[k].absolute = 1;
      }
      return;
   }
   v = result(c, id, n);
   for (k = 0; k < n; k++)
   {
      unsigned d = v->c[k].reg, t;
      switch (inst)
      {
         case 6: /* FSign */
         {
            mxw_comp below;
            t = scratch_reg(c);
            a[k] = in_reg(c, a[k], 1);
            fset(c, t, MXW_GT, a[k], zero);
            below = comp_reg(scratch_reg(c));
            fset(c, below.reg, MXW_LT, a[k], zero);
            below.neg = 1;
            fadd(c, d, comp_reg(t), below, 0);
            break;
         }
         case 8: /* Floor */
            ffloor(c, d, a[k]);
            break;
         case 10: /* Fract */
         {
            mxw_comp whole;
            t = scratch_reg(c);
            a[k] = in_reg(c, a[k], 1);
            ffloor(c, t, a[k]);
            whole = comp_reg(t);
            whole.neg = 1;
            fadd(c, d, a[k], whole, 0);
            break;
         }
         case 13: /* Sin */
            mufu(c, d, MXW_SIN, a[k]);
            break;
         case 26: /* Pow: 2^(b * log2 a) */
            t = scratch_reg(c);
            mufu(c, t, MXW_LG2, a[k]);
            fmul(c, t, comp_reg(t), b[k]);
            mufu(c, d, MXW_EX2, comp_reg(t));
            break;
         case 30: /* Log2 */
            mufu(c, d, MXW_LG2, a[k]);
            break;
         case 43: /* FClamp */
            if (is_const(&b[k], 0) && is_const(&e[k], 0x3f800000u))
               fadd(c, d, a[k], zero, 1);
            else
            {
               t = scratch_reg(c);
               fminmax(c, t, a[k], b[k], 1);
               fminmax(c, d, comp_reg(t), e[k], 0);
            }
            break;
         case 46: /* FMix: a + (b - a) * t */
         {
            mxw_comp m = a[k];
            t = scratch_reg(c);
            m.neg ^= 1;
            fadd(c, t, b[k], m, 0);
            ffma(c, d, comp_reg(t), e[k], a[k]);
            break;
         }
         case 48: /* Step(edge, x): x >= edge */
            fset(c, d, MXW_GE, b[k], a[k]);
            break;
         default:
            MXW_FAIL(c);
            return;
      }
   }
   (void)one;
}

/* ---- variables ---- */

static unsigned storage(const mxw_ctx *c, uint32_t var) { return c->p.ids[var].a; }

static int builtin(const mxw_ctx *c, uint32_t var)
{
   return (c->p.ids[var].flags & SPVP_F_HAS_BUILTIN) ? (int)c->p.deco[var].builtin : -1;
}

static int is_array(const mxw_ctx *c, uint32_t var) { return c->p.ids[spvp_pointee(&c->p, var)].kind == SPVP_TYPE_ARRAY; }

/* bytes from one element of a local array to the next */
static unsigned array_stride(unsigned comps) { return comps > 2 ? 16 : comps * 4; }

static uint32_t array_elem(const mxw_ctx *c, uint32_t var) { return c->p.ids[spvp_pointee(&c->p, var)].a; }

/* the constant buffer slot and the byte offset a chain into a block reaches */
static int block_member(mxw_ctx *c, const mxw_ptr *pt, unsigned *slot, uint32_t *offset, uint32_t *stride)
{
   uint32_t var = pt->var, member;
   const spvp_struct_info *s = spvp_struct(&c->p, spvp_pointee(&c->p, var));
   unsigned ubo;
   if (!s || !pt->count || c->p.ids[pt->idx[0]].kind != SPVP_CONSTANT)
      return -1;
   member = c->p.ids[pt->idx[0]].a;
   if (member >= s->count)
      return -1;
   if (storage(c, var) == SPVP_SC_PUSH_CONSTANT)
      ubo = c->b->mxw_push_ubo;
   else
   {
      uint32_t binding = c->p.deco[var].binding;
      if (binding >= MXW_MAX_BINDINGS)
         return -1;
      ubo = c->b->mxw_ubo[binding];
   }
   if (ubo >= 16)
      return -1;
   /* deko3d has its own constants at c0 and the module's at c1 */
   *slot   = ubo + 2;
   *offset = s->offset[member];
   *stride = c->p.ids[s->member_type[member]].kind == SPVP_TYPE_ARRAY
      ? c->p.deco[s->member_type[member]].array_stride : 0;
   return 0;
}

/* an index's bytes, in a register */
static unsigned scaled(mxw_ctx *c, mxw_comp ix, uint32_t stride)
{
   unsigned r = scratch_reg(c), sh = 0;
   while ((1u << sh) < stride)
      sh++;
   if ((1u << sh) != stride)
      imul(c, r, ix, comp_imm(stride));
   else if (sh)
      shift(c, r, ix, comp_imm(sh), 1);
   else
      mov(c, r, ix, MXW_PT, 0);
   return r;
}

static void load(mxw_ctx *c, uint32_t id, uint32_t pointer)
{
   unsigned k, n = c->p.ids[id].comps;
   const spvp_id *pid = &c->p.ids[pointer];
   const mxw_ptr *pt;
   unsigned sc;

   if (pid->kind == SPVP_VARIABLE)
   {
      mxw_val *v;
      sc = storage(c, pointer);
      if (sc == SPVP_SC_UNIFORM_CONSTANT)
      {
         v = new_val(c, id, 0);
         v->is_image = 1;
         v->binding  = (uint16_t)c->p.deco[pointer].binding;
         return;
      }
      if (sc == SPVP_SC_INPUT || c->alias[id])
      {
         /* an input's registers never change, and nothing writes these
          * while the value is read */
         v = new_val(c, id, n);
         for (k = 0; k < n; k++)
            v->c[k] = comp_reg((unsigned)c->var_reg[pointer] + k);
         return;
      }
      v = result(c, id, n);
      for (k = 0; k < n; k++)
         mov(c, v->c[k].reg, comp_reg((unsigned)c->var_reg[pointer] + k), MXW_PT, 0);
      return;
   }
   if (pid->kind != SPVP_VALUE || !c->ptr[pointer].var)
   {
      MXW_FAIL(c);
      return;
   }
   pt = &c->ptr[pointer];
   sc = storage(c, pt->var);
   if (sc == SPVP_SC_FUNCTION)
   {
      /* LDL */
      mxw_comp ix = lane(c, pt->idx[0], 0);
      unsigned stride = array_stride(n), row = n > 2 ? 4 : n;
      uint32_t at = c->var_mem[pt->var];
      unsigned addr = MXW_RZ, r;
      mxw_ins *i;
      if (ix.kind == MXW_C_IMM)
         at += ix.bits * stride;
      else
         addr = scaled(c, ix, stride);
      r = result_row(c, id, n, row);
      i = begin(c, 0xef400000u, MXW_VARIABLE);
      field(i, 0x30, 3, row == 4 ? 6 : row == 2 ? 5 : 4);
      field(i, 0x14, 24, at);
      gpr(i, 0x08, addr, 1);
      dst(i, r, row);
      return;
   }
   if (sc == SPVP_SC_UNIFORM || sc == SPVP_SC_PUSH_CONSTANT)
   {
      unsigned slot;
      uint32_t offset, stride;
      if (block_member(c, pt, &slot, &offset, &stride))
      {
         MXW_FAIL(c);
         return;
      }
      if (pt->count == 2)
      {
         mxw_comp ix = lane(c, pt->idx[1], 0);
         if (ix.kind != MXW_C_IMM)
         {
            /* LDC: a word at a time, as they may be the last of the buffer */
            unsigned addr = scaled(c, ix, stride);
            mxw_val *v = result(c, id, n);
            for (k = 0; k < n; k++)
            {
               mxw_ins *i = begin(c, 0xef900000u, MXW_VARIABLE);
               field(i, 0x30, 3, 4);
               field(i, 0x24, 5, slot);
               field(i, 0x14, 16, offset + 4 * k);
               gpr(i, 0x08, addr, 1);
               dst(i, v->c[k].reg, 1);
            }
            return;
         }
         offset += stride * ix.bits;
      }
      if (offset & 3)
         MXW_FAIL(c);
      {
         mxw_val *v = new_val(c, id, n);
         for (k = 0; k < n; k++)
         {
            v->c[k].kind = MXW_C_CB;
            v->c[k].reg  = (uint8_t)slot;
            v->c[k].bits = offset + 4 * k;
         }
      }
      return;
   }
   MXW_FAIL(c);
}

static void store(mxw_ctx *c, uint32_t pointer, uint32_t value)
{
   const spvp_id *pid = &c->p.ids[pointer];
   const mxw_ptr *pt;
   unsigned pred = c->guarded ? c->gpred : MXW_PT, inv = c->guarded ? c->ginv : 0;
   unsigned k, n = get(c, value)->n;
   mxw_comp v[4];
   mxw_ins *i;

   if (n > 4)
   {
      MXW_FAIL(c);
      return;
   }
   for (k = 0; k < n; k++)
      v[k] = lane(c, value, k);
   if (pid->kind == SPVP_VARIABLE)
   {
      unsigned base = c->var_reg[pointer];
      /* a value that reads the variable itself was copied when it was
       * loaded (alias), so the order here does not matter */
      for (k = 0; k < n; k++)
         mov(c, base + k, v[k], pred, inv);
      return;
   }
   if (pid->kind != SPVP_VALUE || !c->ptr[pointer].var)
   {
      MXW_FAIL(c);
      return;
   }
   pt = &c->ptr[pointer];
   if (c->p.ids[pt->idx[0]].kind != SPVP_CONSTANT)
   {
      MXW_FAIL(c);
      return;
   }
   if (storage(c, pt->var) == SPVP_SC_OUTPUT && builtin(c, pt->var) == SPVP_BI_CLIP_DISTANCE
         && c->p.ids[pt->idx[0]].a == 0)
   {
      mov(c, c->var_reg[pt->var], v[0], pred, inv);
      return;
   }
   if (storage(c, pt->var) == SPVP_SC_FUNCTION)
   {
      /* STL */
      uint32_t at = c->var_mem[pt->var] + c->p.ids[pt->idx[0]].a * array_stride(n);
      unsigned done = 0;
      while (done < n)
      {
         unsigned m = n - done >= 4 ? 4 : n - done >= 2 ? 2 : 1;
         unsigned r;
         mxw_comp zero = plain(v[done]);
         r = m == 1 && is_reg(&zero) && !zero.neg && !zero.absolute ? zero.reg : in_row(c, v + done, m);
         i = begin(c, 0xef500000u, MXW_VARIABLE);
         field(i, 0x30, 3, m == 4 ? 6 : m == 2 ? 5 : 4);
         field(i, 0x14, 24, at + done * 4);
         gpr(i, 0x08, MXW_RZ, 0);
         gpr(i, 0x00, r, m);
         if (pred != MXW_PT)
            guard(i, pred, inv);
         done += m;
      }
      return;
   }
   MXW_FAIL(c);
}

/* ---- images ---- */

/* the words of deko3d's own constants the fragment stage's texture and
 * image handles are at, which an instruction names its texture by */
#define MXW_FRAG_TEXTURES (0x690u / 4u)
#define MXW_FRAG_IMAGES   (MXW_FRAG_TEXTURES + 32u)

static int image_of(mxw_ctx *c, uint32_t id, unsigned *binding)
{
   const mxw_val *v = get(c, id);
   if (!v->is_image || v->binding >= 32 || c->p.stage != 4)
   {
      MXW_FAIL(c);
      return -1;
   }
   *binding = v->binding;
   if (c->p.ids[c->p.ids[id].type].c != 2)
      c->textures |= 1u << v->binding;
   return 0;
}

static void sample(mxw_ctx *c, uint32_t id, const uint32_t *w, int explicit_lod)
{
   unsigned binding, coord, lod = MXW_RZ, r;
   mxw_comp xy[2];
   mxw_ins *i;
   if (image_of(c, w[3], &binding))
      return;
   xy[0] = lane(c, w[4], 0);
   xy[1] = lane(c, w[4], 1);
   coord = in_row(c, xy, 2);
   if (explicit_lod)
      lod = in_reg(c, lane(c, w[6], 0), 0).reg;
   r = result_row(c, id, 4, 4);
   i = begin(c, 0xc0380000u, MXW_VARIABLE); /* TEX, or TEX.LL and .LZ */
   field(i, 0x37, 2, !explicit_lod ? 0 : lod == MXW_RZ ? 1 : 3);
   field(i, 0x24, 13, MXW_FRAG_TEXTURES + binding);
   field(i, 0x1f, 4, 0xf);
   field(i, 0x1d, 2, 1);
   gpr(i, 0x14, lod, 1);
   gpr(i, 0x08, coord, 2);
   dst(i, r, 4);
}

static void fetch(mxw_ctx *c, uint32_t id, const uint32_t *w)
{
   unsigned binding, coord, lod, r;
   mxw_comp xy[2];
   mxw_ins *i;
   if (image_of(c, w[3], &binding))
      return;
   if (c->p.ids[c->p.ids[w[3]].type].b)
   {
      /* a multisampled texel: the renderer binds what it resolved instead
       * (vkr_shader_config's ms_resolved) */
      MXW_FAIL(c);
      return;
   }
   xy[0] = lane(c, w[4], 0);
   xy[1] = lane(c, w[4], 1);
   coord = in_row(c, xy, 2);
   lod   = in_reg(c, lane(c, w[6], 0), 0).reg;
   r = result_row(c, id, 4, 4);
   i = begin(c, 0xdc380000u, MXW_VARIABLE); /* TLD */
   field(i, 0x37, 1, lod != MXW_RZ);
   field(i, 0x24, 13, MXW_FRAG_TEXTURES + binding);
   field(i, 0x1f, 4, 0xf);
   field(i, 0x1d, 2, 1);
   gpr(i, 0x14, lod, 1);
   gpr(i, 0x08, coord, 2);
   dst(i, r, 4);
}

static void query_size(mxw_ctx *c, uint32_t id, const uint32_t *w, int with_lod)
{
   unsigned binding, lod, r;
   mxw_ins *i;
   if (image_of(c, w[3], &binding))
      return;
   lod = with_lod ? in_reg(c, lane(c, w[4], 0), 0).reg : MXW_RZ;
   r = result_row(c, id, 2, 2);
   i = begin(c, 0xdf480000u, MXW_VARIABLE); /* TXQ */
   field(i, 0x24, 13, MXW_FRAG_TEXTURES + binding);
   field(i, 0x1f, 4, 3);
   field(i, 0x16, 6, 1);
   gpr(i, 0x08, lod, 1);
   dst(i, r, 2);
}

/* the one storage image there is has 32 bits a texel, a float */
static int storage_image(mxw_ctx *c, uint32_t id, unsigned *image)
{
   unsigned binding;
   if (image_of(c, id, &binding))
      return -1;
   if (binding >= MXW_MAX_BINDINGS || c->b->mxw_image[binding] >= 8)
   {
      MXW_FAIL(c);
      return -1;
   }
   *image = MXW_FRAG_IMAGES + c->b->mxw_image[binding];
   c->images |= 1u << c->b->mxw_image[binding];
   return 0;
}

static void image_read(mxw_ctx *c, uint32_t id, const uint32_t *w)
{
   unsigned image, coord, r;
   mxw_comp xy[2];
   mxw_val *v;
   mxw_ins *i;
   if (storage_image(c, w[3], &image))
      return;
   xy[0] = lane(c, w[4], 0);
   xy[1] = lane(c, w[4], 1);
   coord = in_row(c, xy, 2);
   v = new_val(c, id, 4);
   r = new_regs(c, 1, 1, c->live[id]);
   v->c[0] = comp_reg(r);
   v->c[1] = v->c[2] = comp_reg(MXW_RZ);
   v->c[3] = comp_imm(0x3f800000u);
   i = begin(c, 0xeb000000u, MXW_VARIABLE); /* SULD.D.2D.32 */
   field(i, 0x34, 1, 1);
   field(i, 0x20, 4, 6);
   field(i, 0x14, 3, 4);
   field(i, 0x33, 1, 1);
   field(i, 0x24, 13, image);
   gpr(i, 0x08, coord, 2);
   dst(i, r, 1);
}

static void image_write(mxw_ctx *c, const uint32_t *w)
{
   unsigned image, coord, r, k;
   mxw_comp xy[2], v[4];
   mxw_ins *i;
   if (storage_image(c, w[1], &image))
      return;
   xy[0] = lane(c, w[2], 0);
   xy[1] = lane(c, w[2], 1);
   for (k = 0; k < 4; k++)
      v[k] = lane(c, w[3], k);
   coord = in_row(c, xy, 2);
   r     = in_row(c, v, 4);
   i = begin(c, 0xeb200000u, MXW_VARIABLE); /* SUST.P.2D.RGBA */
   field(i, 0x20, 4, 6);
   field(i, 0x14, 4, 0xf);
   field(i, 0x33, 1, 1);
   field(i, 0x24, 13, image);
   gpr(i, 0x08, coord, 2);
   gpr(i, 0x00, r, 4);
}

/* ---- control flow ---- */

static int32_t new_label(mxw_ctx *c)
{
   if (c->n_labels >= MXW_MAX_LABELS)
   {
      MXW_FAIL(c);
      return 0;
   }
   c->label_at[c->n_labels] = -1;
   return (int32_t)c->n_labels++;
}

static void sync(mxw_ctx *c, unsigned pred, unsigned inv)
{
   mxw_ins *i = begin(c, 0xf0f80000u, MXW_FLOW);
   field(i, 0, 5, 0xf);
   guard(i, pred, inv);
}

/* Whether the selection whose OpBranchConditional is at word @at can run
 * without a branch: arms short, of arithmetic and stores, or one that is
 * a kill */
static int short_arms(mxw_ctx *c, unsigned at, uint32_t merge)
{
   const uint32_t *words = c->p.w;
   unsigned n = 0;
   for (at += words[at] >> 16; at < c->p.code_end; at += words[at] >> 16)
   {
      const uint32_t *w = words + at;
      switch (w[0] & 0xffffu)
      {
         case 248: /* OpLabel */
            if (w[1] == merge)
               return n <= MXW_MAX_ARM;
            break;
         case 249: case 252: /* OpBranch, OpKill */
            break;
         case 87: case 88: case 95: case 98: case 99: case 103: case 104: /* of images */
         case 207: case 208: case 209: /* derivatives */
         case 247: case 250: case 253: /* a selection inside, OpReturn */
            return 0;
         case 65: case 79: case 81: case 127: case 124: /* views */
            break;
         case 61: /* OpLoad: an index may be one only where the arm runs */
            if (c->p.ids[w[3]].kind == SPVP_VALUE)
            {
               const uint32_t *chain = words + c->p.ids[w[3]].first_word;
               unsigned k;
               for (k = 4; k < chain[0] >> 16; k++)
                  if (c->p.ids[chain[k]].kind != SPVP_CONSTANT)
                     return 0;
            }
            n += c->p.ids[w[2]].comps;
            break;
         default:
            n += c->p.ids[w[2]].kind == SPVP_VALUE && c->p.ids[w[2]].comps ? c->p.ids[w[2]].comps : 1;
            break;
      }
      if (n > MXW_MAX_ARM)
         return 0;
   }
   return 0;
}

static void new_block(mxw_ctx *c) { c->block = ++c->blocks; }

static void branch_conditional(mxw_ctx *c, const uint32_t *w, uint32_t merge)
{
   mxw_if *f;
   mxw_comp p;
   mxw_ins *i;
   if (c->n_ifs >= MXW_MAX_DEPTH || !merge)
   {
      MXW_FAIL(c);
      return;
   }
   f = &c->ifs[c->n_ifs++];
   memset(f, 0, sizeof(*f));
   f->else_label  = w[3];
   f->merge_label = merge;
   f->has_else    = w[3] != merge;
   f->flat        = (uint8_t)short_arms(c, (unsigned)(w - c->p.w), merge);
   p = lane(c, w[1], 0);
   if (f->flat)
   {
      /* the arms are of this block, their stores guarded: the predicate is
       * kept to the end of them, P5 being the one a compare inside uses */
      if (p.kind != MXW_C_PRED)
      {
         unsigned q = new_pred(c, MXW_FOREVER - 1);
         if (q == MXW_PT)
         {
            f->flat = 0;
            p = in_pred(c, p, 5);
         }
         else
            p = in_pred(c, p, q);
      }
   }
   else
      p = in_pred(c, p, 5);
   if (f->flat)
   {
      f->pred = p.reg;
      f->inv  = p.neg;
      f->until = 0;
      if (p.reg < MXW_PREDS && c->pbusy[p.reg])
      {
         if (c->prelease[p.reg] < MXW_FOREVER - 1)
            f->until = c->prelease[p.reg];
         c->prelease[p.reg] = MXW_FOREVER - 1;
      }
      c->guarded = 1;
      c->gpred   = f->pred;
      c->ginv    = f->inv;
      return;
   }
   f->l_merge = new_label(c);
   i = begin(c, 0xe2900000u, MXW_FLOW_INSIDE); /* SSY, which has no guard */
   i->lo    = 0;
   i->label = f->l_merge;
   if (f->has_else)
   {
      f->l_else = new_label(c);
      i = begin(c, 0xe2400000u, MXW_FLOW); /* BRA */
      field(i, 0, 5, 0xf);
      guard(i, p.reg, !p.neg);
      i->label = f->l_else;
   }
   else
      sync(c, p.reg, !p.neg);
   new_block(c);
}

static void label(mxw_ctx *c, uint32_t id)
{
   mxw_if *f;
   if (!c->n_ifs)
      return;
   f = &c->ifs[c->n_ifs - 1];
   if (f->has_else && id == f->else_label)
   {
      c->dead = 0;
      if (f->flat)
      {
         c->gpred = f->pred;
         c->ginv  = (uint8_t)!f->inv;
         return;
      }
      sync(c, MXW_PT, 0);
      c->label_at[f->l_else] = (int32_t)c->n_ins;
      new_block(c);
   }
   else if (id == f->merge_label)
   {
      c->dead = 0;
      if (f->flat)
      {
         c->guarded = 0;
         if (f->pred < MXW_PREDS)
            c->prelease[f->pred] = f->until > c->index ? f->until : c->index;
         c->n_ifs--;
         return;
      }
      sync(c, MXW_PT, 0);
      c->label_at[f->l_merge] = (int32_t)c->n_ins;
      c->n_ifs--;
      new_block(c);
   }
}

static void kill(mxw_ctx *c)
{
   mxw_ins *i = begin(c, 0xe3300000u, MXW_FLOW_INSIDE);
   field(i, 0, 5, 0xf);
   if (c->guarded)
      guard(i, c->gpred, c->ginv);
   c->kills = 1;
   c->dead  = 1;
}

/* ---- inputs and outputs ---- */

#define MXW_ATTR_POSITION 0x70u
#define MXW_ATTR_GENERIC  0x80u
#define MXW_ATTR_CLIP     0x2c0u

/* what the walk back over the function finds: until when each value or a
 * view of it is read, and which loads need no copy */
static void find_lives(mxw_ctx *c, uint32_t first_index)
{
   const uint32_t *words = c->p.w;
   uint32_t at, k, index = first_index;
   uint32_t n = 0;
   uint32_t merges[MXW_MAX_DEPTH];
   unsigned depth;
   /* the instructions' places, the scratch that code is written to later
    * being free now */
   uint32_t *place = c->out;
   const uint32_t room = (uint32_t)(sizeof(c->out) / sizeof(c->out[0]));

   for (k = 0; k < c->p.bound; k++)
   {
      c->live[k]       = c->p.ids[k].last_use;
      c->next_store[k] = MXW_FOREVER;
      c->alias[k]      = 0;
      c->stored[k]     = 0;
   }
   depth = 0;
   for (at = c->p.code_begin; at < c->p.code_end; at += words[at] >> 16)
   {
      if (n >= room)
      {
         MXW_FAIL(c);
         return;
      }
      if ((words[at] & 0xffffu) == 247 && depth < MXW_MAX_DEPTH)      /* OpSelectionMerge */
         merges[depth++] = words[at + 1];
      else if ((words[at] & 0xffffu) == 248 && depth && merges[depth - 1] == words[at + 1])
         depth--;
      else if ((words[at] & 0xffffu) == 62 && !c->stored[words[at + 1]])
         c->stored[words[at + 1]] = depth ? 2 : 1;
      place[n++] = at;
   }
   while (n-- > 0)
   {
      const uint32_t *w = words + place[n];
      unsigned len = w[0] >> 16;
      index = first_index + n;
      switch (w[0] & 0xffffu)
      {
         case 62: /* OpStore */
            c->next_store[w[1]] = index;
            break;
         case 61: /* OpLoad */
            if (c->p.ids[w[3]].kind == SPVP_VARIABLE)
            {
               c->alias[w[2]] = c->live[w[2]] < c->next_store[w[3]];
               if (c->live[w[2]] > c->live[w[3]])
                  c->live[w[3]] = c->live[w[2]];
            }
            else if (c->live[w[2]] > c->live[w[3]])
               c->live[w[3]] = c->live[w[2]];
            break;
         case 79: case 81: case 100: case 124: case 127: case 168: /* views of one value */
            if (c->live[w[2]] > c->live[w[3]])
               c->live[w[3]] = c->live[w[2]];
            break;
         case 80: /* OpCompositeConstruct: a view of each */
            for (k = 3; k < len; k++)
               if (c->live[w[2]] > c->live[w[k]])
                  c->live[w[k]] = c->live[w[2]];
            break;
         case 12: /* OpExtInst: FAbs is one */
            if (w[4] == 4 && c->live[w[2]] > c->live[w[5]])
               c->live[w[5]] = c->live[w[2]];
            break;
         case 65: /* OpAccessChain: its index is read where the pointer is */
            for (k = 4; k < len; k++)
               if (c->live[w[2]] > c->live[w[k]])
                  c->live[w[k]] = c->live[w[2]];
            break;
         default:
            break;
      }
   }
}

static void ipa(mxw_ctx *c, unsigned d, uint32_t attr, unsigned mode, unsigned w)
{
   mxw_ins *i = begin(c, 0xe0000000u, MXW_VARIABLE);
   field(i, 0x36, 2, mode);
   field(i, 0x2f, 3, 7);
   field(i, 0x1c, 10, attr);
   field(i, 0x08, 8, MXW_RZ);
   gpr(i, 0x14, w, 1);
   field(i, 0x27, 8, MXW_RZ);
   dst(i, d, 1);
}

static void read_inputs(mxw_ctx *c)
{
   unsigned i, k, w = MXW_RZ;
   int persp = 0;

   if (c->p.stage == 4)
   {
      for (i = 0; i < c->p.n_vars; i++)
      {
         uint32_t v = c->p.vars[i];
         if (storage(c, v) == SPVP_SC_INPUT && builtin(c, v) < 0 && c->live[v]
               && !(c->p.ids[v].flags & (SPVP_F_FLAT | SPVP_F_NOPERSPECTIVE)) && c->p.ids[v].scalar == SPVP_FLOAT)
            persp = 1;
      }
      if (persp)
      {
         /* one over the interpolated 1/w */
         unsigned t = scratch_reg(c);
         w = scratch_reg(c);
         ipa(c, t, MXW_ATTR_POSITION + 12, 0, MXW_RZ);
         mufu(c, w, MXW_RCP, comp_reg(t));
      }
   }
   for (i = 0; i < c->p.n_vars; i++)
   {
      uint32_t v = c->p.vars[i];
      unsigned n = c->p.ids[v].comps, loc = c->p.deco[v].location, r;
      if (storage(c, v) != SPVP_SC_INPUT || !c->live[v])
         continue;
      if (builtin(c, v) == SPVP_BI_FRAG_COORD)
      {
         r = new_regs(c, 4, 4, c->live[v]);
         for (k = 0; k < 4; k++)
            ipa(c, r + k, MXW_ATTR_POSITION + 4 * k, 0, MXW_RZ);
         c->frag_mask = 0xf;
      }
      else if (loc >= 32 || builtin(c, v) >= 0)
      {
         MXW_FAIL(c);
         return;
      }
      else if (c->p.stage == 4)
      {
         /* the header's names for the ways: 1 flat, 2 perspective, 3 not */
         unsigned way = 2;
         if ((c->p.ids[v].flags & SPVP_F_FLAT) || c->p.ids[v].scalar != SPVP_FLOAT)
            way = 1;
         else if (c->p.ids[v].flags & SPVP_F_NOPERSPECTIVE)
            way = 3;
         r = new_regs(c, n, 1, c->live[v]);
         for (k = 0; k < n; k++)
            ipa(c, r + k, MXW_ATTR_GENERIC + 16 * loc + 4 * k, way == 1 ? 2 : way == 2 ? 1 : 0, way == 2 ? w : MXW_RZ);
         c->in_mask[loc] = (uint8_t)((1u << n) - 1u);
         c->in_mode[loc] = (uint8_t)way;
      }
      else
      {
         mxw_ins *a;
         r = new_regs(c, n, align_of(n), c->live[v]);
         a = begin(c, 0xefd80000u, MXW_VARIABLE); /* ALD */
         field(a, 0x2f, 2, n - 1);
         field(a, 0x27, 8, MXW_RZ);
         field(a, 0x14, 10, MXW_ATTR_GENERIC + 16 * loc);
         field(a, 0x08, 8, MXW_RZ);
         dst(a, r, n);
         c->in_mask[loc] = (uint8_t)((1u << n) - 1u);
      }
      c->var_reg[v] = (uint8_t)r;
   }
}

/* a variable that need not be written before it is read: nothing, not
 * what the register had */
static void start_at_zero(mxw_ctx *c, uint32_t var, unsigned n)
{
   unsigned k;
   if (c->stored[var] != 1)
      for (k = 0; k < n; k++)
         mov(c, (unsigned)c->var_reg[var] + k, comp_reg(MXW_RZ), MXW_PT, 0);
}

static void hold_reg(mxw_ctx *c, unsigned r)
{
   c->busy[r]    = 2;
   c->release[r] = MXW_FOREVER;
   if (r + 1 > c->gprs)
      c->gprs = r + 1;
}

/* the outputs' registers, those of a fragment shader the ones they are
 * handed over in, and the locals' */
static void give_registers(mxw_ctx *c)
{
   unsigned i, k;
   uint32_t id;

   if (c->p.stage == 4)
      for (i = 0; i < c->p.n_vars; i++)
      {
         uint32_t v = c->p.vars[i];
         if (storage(c, v) != SPVP_SC_OUTPUT)
            continue;
         if (builtin(c, v) == SPVP_BI_FRAG_DEPTH)
            c->writes_depth = 1;
         else if (c->p.deco[v].location < 8)
            c->color_mask |= 1u << c->p.deco[v].location;
         else
            MXW_FAIL(c);
      }
   for (i = 0; i < 8; i++)
      c->colors += (c->color_mask >> i) & 1u;
   for (i = 0; i < c->p.n_vars; i++)
   {
      uint32_t v = c->p.vars[i];
      int bi = builtin(c, v);
      unsigned n = c->p.ids[v].comps, r;
      if (storage(c, v) != SPVP_SC_OUTPUT)
         continue;
      if (c->p.stage == 4)
      {
         if (bi == SPVP_BI_FRAG_DEPTH)
         {
            /* past the colours and where a sample mask would be */
            r = c->colors * 4 + 1;
            n = 1;
         }
         else
         {
            unsigned below = 0;
            for (k = 0; k < c->p.deco[v].location; k++)
               below += (c->color_mask >> k) & 1u;
            r = below * 4;
            n = 4;
         }
         for (k = 0; k < n; k++)
            hold_reg(c, r + k);
      }
      else
      {
         if (bi == SPVP_BI_CLIP_DISTANCE)
            n = 1;
         r = new_regs(c, n, align_of(n), MXW_FOREVER);
      }
      c->var_reg[v] = (uint8_t)r;
      /* (a clip distance is stored to through a chain, always) */
      if (bi != SPVP_BI_CLIP_DISTANCE)
         start_at_zero(c, v, n);
   }
   for (id = 1; id < c->p.bound; id++)
   {
      const spvp_id *s = &c->p.ids[id];
      if (s->kind != SPVP_VARIABLE || s->a != SPVP_SC_FUNCTION)
         continue;
      if (is_array(c, id))
      {
         uint32_t elem = array_elem(c, id);
         c->var_mem[id] = c->local_bytes;
         c->local_bytes += (c->p.ids[spvp_pointee(&c->p, id)].b * array_stride(c->p.ids[elem].comps) + 15u) & ~15u;
      }
      else if (s->comps)
      {
         c->var_reg[id] = (uint8_t)new_regs(c, s->comps, 1, MXW_FOREVER);
         start_at_zero(c, id, s->comps);
      }
      else
         MXW_FAIL(c);
   }
}

static void finish(mxw_ctx *c)
{
   unsigned i;
   mxw_ins *a;
   if (c->p.stage == 0)
      for (i = 0; i < c->p.n_vars; i++)
      {
         uint32_t v = c->p.vars[i], attr;
         unsigned n = c->p.ids[v].comps;
         int bi = builtin(c, v);
         if (storage(c, v) != SPVP_SC_OUTPUT)
            continue;
         if (bi == SPVP_BI_POSITION)
            attr = MXW_ATTR_POSITION;
         else if (bi == SPVP_BI_CLIP_DISTANCE)
         {
            attr = MXW_ATTR_CLIP;
            n    = 1;
            c->clip_written = 1;
         }
         else if (c->p.deco[v].location < 32)
         {
            attr = MXW_ATTR_GENERIC + 16 * c->p.deco[v].location;
            c->out_mask[c->p.deco[v].location] = (uint8_t)((1u << n) - 1u);
         }
         else
         {
            MXW_FAIL(c);
            return;
         }
         a = begin(c, 0xeff00000u, MXW_VARIABLE); /* AST */
         field(a, 0x2f, 2, n - 1);
         field(a, 0x27, 8, MXW_RZ);
         field(a, 0x14, 10, attr);
         field(a, 0x08, 8, MXW_RZ);
         gpr(a, 0x00, c->var_reg[v], n);
      }
   else
      for (i = 0; i < c->p.n_vars; i++)
      {
         /* a depth is handed over between 0 and 1, as uam does it */
         uint32_t v = c->p.vars[i];
         if (storage(c, v) == SPVP_SC_OUTPUT && builtin(c, v) == SPVP_BI_FRAG_DEPTH)
            fadd(c, c->var_reg[v], comp_reg(c->var_reg[v]), comp_reg(MXW_RZ), 1);
      }
   a = begin(c, 0xe3000000u, MXW_FLOW); /* EXIT */
   field(a, 0, 5, 0xf);
}

/* ---- the function ---- */

static void instruction(mxw_ctx *c, const uint32_t *w, unsigned len)
{
   unsigned op = w[0] & 0xffffu, k, n;
   mxw_comp a[4];
   mxw_val *v;

   switch (op)
   {
      case 61: load(c, w[2], w[3]); return;       /* OpLoad */
      case 62: store(c, w[1], w[2]); return;      /* OpStore */
      case 65: /* OpAccessChain */
         c->ptr[w[2]].var    = w[3];
         c->ptr[w[2]].count  = len - 4;
         c->ptr[w[2]].idx[0] = len > 4 ? w[4] : 0;
         c->ptr[w[2]].idx[1] = len > 5 ? w[5] : 0;
         if (len < 5 || len > 6)
            MXW_FAIL(c);
         return;
      case 79: /* OpVectorShuffle, of one vector */
         if (w[3] != w[4] || len < 6 || len > 9)
         {
            MXW_FAIL(c);
            return;
         }
         n = len - 5;
         for (k = 0; k < n; k++)
            a[k] = lane(c, w[3], w[5 + k] < 4 ? w[5 + k] : 0);
         v = new_val(c, w[2], n);
         memcpy(v->c, a, n * sizeof(a[0]));
         return;
      case 80: /* OpCompositeConstruct */
      {
         unsigned part, at = 0;
         n = c->p.ids[w[2]].comps;
         for (part = 3; part < len; part++)
         {
            unsigned pn = get(c, w[part])->n;
            for (k = 0; k < pn && at < 4; k++)
               a[at++] = lane(c, w[part], k);
         }
         if (at != n)
         {
            MXW_FAIL(c);
            return;
         }
         v = new_val(c, w[2], n);
         memcpy(v->c, a, n * sizeof(a[0]));
         return;
      }
      case 81: /* OpCompositeExtract */
         a[0] = lane(c, w[3], w[4]);
         v = new_val(c, w[2], 1);
         v->c[0] = a[0];
         return;
      case 100: /* OpImage: the same binding */
         get(c, w[3]);
         c->val[w[2]] = c->val[w[3]];
         return;
      case 87: sample(c, w[2], w, 0); return;
      case 88: sample(c, w[2], w, 1); return;
      case 95: fetch(c, w[2], w); return;
      case 98: image_read(c, w[2], w); return;
      case 99: image_write(c, w); return;
      case 103: query_size(c, w[2], w, 1); return;
      case 104: query_size(c, w[2], w, 0); return;
      case 12: /* OpExtInst */
         if (w[3] != c->p.glsl)
            MXW_FAIL(c);
         else
            ext_inst(c, w[2], w);
         return;
      case 128: binary(c, w[2], MXW_OP_IADD, w[3], w[4]); return;
      case 129: binary(c, w[2], MXW_OP_ADD, w[3], w[4]); return;
      case 130: binary(c, w[2], MXW_OP_ISUB, w[3], w[4]); return;
      case 131: binary(c, w[2], MXW_OP_SUB, w[3], w[4]); return;
      case 132: binary(c, w[2], MXW_OP_IMUL, w[3], w[4]); return;
      case 133: binary(c, w[2], MXW_OP_MUL, w[3], w[4]); return;
      case 195: binary(c, w[2], MXW_OP_SHR, w[3], w[4]); return;
      case 197: binary(c, w[2], MXW_OP_OR, w[3], w[4]); return;
      case 199: binary(c, w[2], MXW_OP_AND, w[3], w[4]); return;
      case 135: divide_int(c, w[2], w[3], w[4], 0); return;
      case 138: divide_int(c, w[2], w[3], w[4], 1); return;
      case 136: divide(c, w[2], w[3], w[4]); return;
      case 166: logical(c, w[2], 1, w[3], w[4]); return;
      case 167: logical(c, w[2], 0, w[3], w[4]); return;
      case 170: compare(c, w[2], MXW_EQ, w[3], w[4], 0); return;
      case 171: compare(c, w[2], MXW_NE, w[3], w[4], 0); return;
      case 173: compare(c, w[2], MXW_GT, w[3], w[4], 0); return;
      case 175: compare(c, w[2], MXW_GE, w[3], w[4], 0); return;
      case 177: compare(c, w[2], MXW_LT, w[3], w[4], 0); return;
      case 179: compare(c, w[2], MXW_LE, w[3], w[4], 0); return;
      case 180: compare(c, w[2], MXW_EQ, w[3], w[4], 1); return;
      case 183: compare(c, w[2], MXW_NEU, w[3], w[4], 1); return;
      case 184: compare(c, w[2], MXW_LT, w[3], w[4], 1); return;
      case 186: compare(c, w[2], MXW_GT, w[3], w[4], 1); return;
      case 188: compare(c, w[2], MXW_LE, w[3], w[4], 1); return;
      case 190: compare(c, w[2], MXW_GE, w[3], w[4], 1); return;
      case 148: /* OpDot */
      {
         mxw_comp x, y;
         unsigned t = scratch_reg(c), d;
         n = get(c, w[3])->n;
         d = new_regs(c, 1, 1, c->live[w[2]]);
         lanes2(c, w[3], w[4], 0, &x, &y);
         fmul(c, t, x, y);
         for (k = 1; k < n; k++)
         {
            lanes2(c, w[3], w[4], k, &x, &y);
            ffma(c, k + 1 == n ? d : t, x, y, comp_reg(t));
         }
         v = new_val(c, w[2], 1);
         v->c[0] = comp_reg(d);
         return;
      }
      case 155: /* OpAll */
      {
         unsigned p;
         mxw_comp all;
         n   = get(c, w[3])->n;
         all = in_pred(c, lane(c, w[3], 0), 5);
         p   = bool_begin(c, w[2]);
         for (k = 1; k < n; k++)
         {
            mxw_comp x = in_pred(c, lane(c, w[3], k), 6);
            psetp(c, k + 1 == n ? p : 5, 0, all, x);
            all = comp_pred(5, 0);
         }
         all = bool_end(c, w[2], p);
         v = new_val(c, w[2], 1);
         v->c[0] = all;
         return;
      }
      default:
         break;
   }

   /* a lane at a time, of one operand or of a condition and two */
   n = c->p.ids[w[2]].kind == SPVP_VALUE ? c->p.ids[w[2]].comps : 0;
   if (!n || n > 4)
   {
      MXW_FAIL(c);
      return;
   }
   for (k = 0; k < n; k++)
      a[k] = lane(c, w[3], k);
   switch (op)
   {
      case 124: /* OpBitcast */
         for (k = 0; k < n; k++)
            if (a[k].kind != MXW_C_IMM && (a[k].neg || a[k].absolute))
            {
               unsigned r = new_regs(c, 1, 1, c->live[w[2]]);
               mov(c, r, a[k], MXW_PT, 0);
               a[k] = comp_reg(r);
            }
         v = new_val(c, w[2], n);
         memcpy(v->c, a, n * sizeof(a[0]));
         return;
      case 127: /* OpFNegate */
         v = new_val(c, w[2], n);
         for (k = 0; k < n; k++)
         {
            v->c[k] = a[k];
            v->c[k].neg ^= 1;
         }
         return;
      case 168: /* OpLogicalNot */
      {
         mxw_comp r[4];
         for (k = 0; k < n; k++)
         {
            r[k] = a[k];
            if (r[k].kind == MXW_C_PRED)
               r[k].neg ^= 1;
            else
            {
               /* a boolean in a register: all its bits or none */
               unsigned d = new_regs(c, 1, 1, c->live[w[2]]);
               lop(c, d, 2, a[k], comp_imm(0xffffffffu));
               r[k] = comp_reg(d);
            }
         }
         v = new_val(c, w[2], n);
         memcpy(v->c, r, n * sizeof(r[0]));
         return;
      }
      case 169: /* OpSelect */
      {
         mxw_comp p, x, y, r[4];
         memset(&p, 0, sizeof(p));
         for (k = 0; k < n; k++)
         {
            unsigned d;
            if (!k || get(c, w[3])->n > 1)
               p = in_pred(c, a[k], 5);
            lanes2(c, w[4], w[5], k, &x, &y);
            d = new_regs(c, 1, 1, c->live[w[2]]);
            select_(c, d, p, x, y);
            r[k] = comp_reg(d);
         }
         v = new_val(c, w[2], n);
         memcpy(v->c, r, n * sizeof(r[0]));
         return;
      }
      default:
         break;
   }
   v = result(c, w[2], n);
   for (k = 0; k < n; k++)
   {
      unsigned d = v->c[k].reg;
      switch (op)
      {
         case 110: to_int(c, d, a[k]); break;   /* OpConvertFToS */
         case 111: to_float(c, d, a[k]); break; /* OpConvertSToF */
         case 126: iadd(c, d, comp_reg(MXW_RZ), a[k], 0, 1); break; /* OpSNegate */
         case 207: derivative(c, d, a[k], 0); break; /* OpDPdx */
         case 208: derivative(c, d, a[k], 1); break; /* OpDPdy */
         case 209: /* OpFwidth */
         {
            mxw_comp x = comp_reg(scratch_reg(c)), y = comp_reg(scratch_reg(c));
            a[k] = in_reg(c, a[k], 0);
            derivative(c, x.reg, a[k], 0);
            derivative(c, y.reg, a[k], 1);
            x.absolute = y.absolute = 1;
            fadd(c, d, x, y, 0);
            break;
         }
         default:
            MXW_FAIL(c);
            return;
      }
   }
}

static void translate(mxw_ctx *c)
{
   const uint32_t *words = c->p.w;
   uint32_t pending_merge = 0;
   unsigned at, i, start = 0;

   /* the parser counted instructions from the module's start */
   for (i = 5; i < c->p.code_begin; i += words[i] >> 16)
      start++;
   find_lives(c, start);
   c->index = start;
   give_registers(c);
   read_inputs(c);

   for (at = c->p.code_begin; at < c->p.code_end && !c->overflow; c->index++)
   {
      const uint32_t *w = words + at;
      unsigned len = w[0] >> 16, op = w[0] & 0xffffu;
      at += len;

      if (c->index != start)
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
         case 54: case 59: case 249: /* OpFunction, OpVariable, OpBranch */
            break;
         case 247: /* OpSelectionMerge */
            pending_merge = w[1];
            break;
         case 250: /* OpBranchConditional */
            branch_conditional(c, w, pending_merge);
            pending_merge = 0;
            break;
         case 252: /* OpKill */
            kill(c);
            break;
         case 253: /* OpReturn */
            finish(c);
            c->returned = 1;
            break;
         default:
            instruction(c, w, len);
            break;
      }
   }
   if (c->n_ifs)
      MXW_FAIL(c);
   if (!c->returned)
      finish(c); /* killed at the top: the rest was never reached */
}

/* the instructions taken into others left out, and the labels moved */
static void compact(mxw_ctx *c)
{
   unsigned i, n = 0, k;
   for (k = 0; k < c->n_labels; k++)
   {
      /* (few: a selection is two at most) */
      int32_t gone = 0;
      for (i = 0; c->label_at[k] > 0 && i < (unsigned)c->label_at[k]; i++)
         gone += c->ins[i].cls == MXW_GONE;
      c->label_at[k] -= gone;
   }
   for (i = 0; i < c->n_ins; i++)
      if (c->ins[i].cls != MXW_GONE)
      {
         if (n != i)
            c->ins[n] = c->ins[i];
         n++;
      }
   c->n_ins = n;
}

/* ---- the order and the waits ---- */

#define MXW_LATENCY      6u
#define MXW_LATENCY_PRED 13u
#define MXW_NO_BAR       7u

typedef struct mxw_board
{
   uint32_t ready[256];      /* the cycle a register's fixed-latency result is there */
   uint32_t pready[8];
   uint8_t  wbar[256];       /* the barrier its result is behind, or none */
   uint8_t  rbar[256];       /* and the one an instruction reading it is */
   uint8_t  pending;         /* barriers set and not yet waited for */
   unsigned next;
} mxw_board;

static void bar_done(mxw_board *s, unsigned bar)
{
   unsigned r;
   for (r = 0; r < 256; r++)
   {
      if (s->wbar[r] == bar)
         s->wbar[r] = MXW_NO_BAR;
      if (s->rbar[r] == bar)
         s->rbar[r] = MXW_NO_BAR;
   }
   s->pending &= (uint8_t)~(1u << bar);
}

static unsigned bar_take(mxw_board *s, uint32_t *wait)
{
   unsigned k, bar = s->next;
   for (k = 0; k < 6; k++)
   {
      bar = (s->next + k) % 6;
      if (!(s->pending & (1u << bar)))
         break;
   }
   if (k == 6)
   {
      /* all in use: the oldest is waited for, and set again */
      bar = s->next;
      *wait |= 1u << bar;
      bar_done(s, bar);
   }
   s->next = (bar + 1) % 6;
   s->pending |= (uint8_t)(1u << bar);
   return bar;
}

static void schedule(mxw_ctx *c)
{
   mxw_board s;
   uint8_t  written[256];
   uint32_t cycle = 0;
   unsigned i, k, r;

   /* from the end: who writes, later, what an instruction reads */
   memset(written, 0, sizeof(written));
   for (i = c->n_ins; i-- > 0;)
   {
      mxw_ins *x = &c->ins[i];
      if (x->cls == MXW_VARIABLE)
         for (k = 0; k < x->nsrcs; k++)
            for (r = 0; r < x->nsrc[k]; r++)
               if (written[x->src[k] + r])
                  x->rd_bar = 1;
      for (r = 0; r < x->ndef; r++)
         written[x->def + r] = 1;
   }

   memset(&s, 0, sizeof(s));
   memset(s.wbar, MXW_NO_BAR, sizeof(s.wbar));
   memset(s.rbar, MXW_NO_BAR, sizeof(s.rbar));
   for (i = 0; i < c->n_ins; i++)
   {
      mxw_ins *x = &c->ins[i];
      uint32_t wait = 0, at = cycle, gap;
      unsigned wr = MXW_NO_BAR, rd = MXW_NO_BAR;

      for (k = 0; k < x->nsrcs; k++)
         for (r = x->src[k]; r < (unsigned)x->src[k] + x->nsrc[k]; r++)
         {
            if (s.wbar[r] != MXW_NO_BAR)
               wait |= 1u << s.wbar[r];
            if (s.ready[r] > at)
               at = s.ready[r];
         }
      for (r = x->def; r < (unsigned)x->def + x->ndef; r++)
      {
         if (s.wbar[r] != MXW_NO_BAR)
            wait |= 1u << s.wbar[r];
         if (s.rbar[r] != MXW_NO_BAR)
            wait |= 1u << s.rbar[r];
         if (s.ready[r] > at)
            at = s.ready[r];
      }
      for (r = 0; r < 7; r++)
         if (((x->psrc | x->pdef) & (1u << r)) && s.pready[r] > at)
            at = s.pready[r];
      if (x->cls == MXW_FLOW)
      {
         /* what comes after may not come from here: nothing is left open */
         wait |= s.pending;
         for (r = 0; r < c->gprs; r++)
            if (s.ready[r] > at)
               at = s.ready[r];
         for (r = 0; r < 7; r++)
            if (s.pready[r] > at)
               at = s.pready[r];
      }
      /* the instruction before is given the cycles to here */
      gap = i ? at - (cycle - 1) : 1;
      if (i)
      {
         mxw_ins *y = &c->ins[i - 1];
         uint32_t least = 1, pw = (y->sched >> 5) & 7u, pr = (y->sched >> 8) & 7u;
         /* a barrier takes a cycle to be set */
         if ((pw < 6 && (wait & (1u << pw))) || (pr < 6 && (wait & (1u << pr))))
            least = 2;
         if (y->cls == MXW_FLOW || y->cls == MXW_FLOW_INSIDE)
            least = 13;
         if (gap < least)
            gap = least;
         if (gap > 15)
            gap = 15;
         y->sched |= gap;
         cycle = cycle - 1 + gap;
      }
      for (k = 0; k < 6; k++)
         if (wait & (1u << k))
            bar_done(&s, k);
      if (x->cls == MXW_VARIABLE)
      {
         if (x->ndef)
            wr = bar_take(&s, &wait);
         /* where nothing writes its operands later, or only once its own
          * result is there, no barrier for them */
         if (x->rd_bar || !x->ndef)
            rd = bar_take(&s, &wait);
         for (r = x->def; r < (unsigned)x->def + x->ndef; r++)
            s.wbar[r] = (uint8_t)wr;
         if (rd != MXW_NO_BAR)
            for (k = 0; k < x->nsrcs; k++)
               for (r = x->src[k]; r < (unsigned)x->src[k] + x->nsrc[k]; r++)
                  s.rbar[r] = (uint8_t)rd;
      }
      else
         for (r = x->def; r < (unsigned)x->def + x->ndef; r++)
            s.ready[r] = cycle + MXW_LATENCY;
      for (r = 0; r < 7; r++)
         if (x->pdef & (1u << r))
            s.pready[r] = cycle + MXW_LATENCY_PRED;
      x->sched = wr << 5 | rd << 8 | wait << 11;
      cycle++;
   }
   if (c->n_ins)
      c->ins[c->n_ins - 1].sched |= 15;
}

/* ---- the module ---- */

/* an instruction's byte offset: a word of waits before every three */
static uint32_t place_of(unsigned i) { return (i / 3 * 4 + i % 3 + 1) * 8; }

static void put_code(mxw_ctx *c)
{
   /* the shader's header is at 0x30 of the code section, the code at 0x80 */
   uint32_t *out = c->out + 32;
   unsigned i, total, n = c->n_ins;

   /* a branch to itself ends it, as uam has it, and empty instructions to
    * a multiple of 64 bytes */
   if (n + 1 < MXW_MAX_INS)
   {
      mxw_ins *x = begin(c, 0xe2400000u, MXW_FLOW);
      field(x, 0, 5, 0xf);
      field(x, 0x14, 24, 0xfffff8u);
      x->sched = 0x7ff;
   }
   while (c->n_ins % 6 && !c->overflow)
   {
      mxw_ins *x = begin(c, 0x50b00000u, MXW_FIXED); /* NOP */
      field(x, 8, 5, 0xf);
      x->sched = 0x7e0;
   }
   total = c->n_ins;
   memset(c->out, 0, 32 * sizeof(uint32_t));
   for (i = 0; i < total; i += 3)
   {
      uint32_t *q = out + i / 3 * 8;
      const mxw_ins *x = &c->ins[i];
      uint32_t s0 = x[0].sched, s1 = x[1].sched, s2 = x[2].sched;
      unsigned k;
      /* 21 bits each */
      q[0] = s0 | s1 << 21;
      q[1] = s1 >> 11 | s2 << 10;
      for (k = 0; k < 3; k++)
      {
         mxw_ins y = x[k];
         if (y.label >= 0)
         {
            int32_t to = c->label_at[y.label];
            if (to < 0)
               MXW_FAIL(c);
            else
               field(&y, 0x14, 24, place_of((unsigned)to) - (place_of(i + k) + 8));
         }
         q[2 + 2 * k] = y.lo;
         q[3 + 2 * k] = y.hi;
      }
   }
   c->code_words = 32 + total / 3 * 8;
}

static void put_bits(uint32_t *h, unsigned bit, uint32_t v) { h[bit / 32] |= v << (bit % 32); }

/* Nvidia's shader program header, 80 bytes */
static void put_header(mxw_ctx *c)
{
   uint32_t *h = c->out + 12;
   uint32_t local = (c->local_bytes + 15u) & ~15u;
   unsigned i, k;

   h[0] = (c->p.stage == 4 ? 2u : 1u) | 3u << 5 | (c->p.stage == 4 ? 5u : 1u) << 10 | 3u << 17;
   if (c->p.stage == 4)
      h[0] |= 1u << 14 | (uint32_t)(c->kills != 0) << 15;
   if (local)
      h[0] |= 1u << 26;
   h[1] = local;
   h[4] = 0xffu << 12;                       /* no output is read back */
   if (c->p.stage == 4)
   {
      h[5] = 1u << 31 | (uint32_t)c->frag_mask << 28;
      for (i = 0; i < 32; i++)
         for (k = 0; k < 4; k++)
            if (c->in_mask[i] & (1u << k))
               h[6 + i / 4] |= (uint32_t)c->in_mode[i] << (i % 4 * 8 + 2 * k);
      for (i = 0; i < 8; i++)
         if (c->color_mask & (1u << i))
            h[18] |= 0xfu << 4 * i;
      if (!c->colors && !c->writes_depth)
         h[18] = 0xf;                        /* it runs only for a colour */
      h[19] = c->writes_depth ? 2u : 0u;
   }
   else
   {
      /* its maps are packed: inputs from byte 24, what is written from
       * byte 50 */
      put_bits(h, 53 * 8 + 4, 0xf);          /* the position */
      for (i = 0; i < 32; i++)
      {
         put_bits(h, 24 * 8 + 4 * i, c->in_mask[i]);
         put_bits(h, 54 * 8 + 4 * i, c->out_mask[i]);
      }
      put_bits(h, 72 * 8, c->clip_written);  /* clip distance 0 */
   }
}

/* deko3d's DKSH: its header and the program's */
static void put_control(mxw_ctx *c, uint32_t code_size)
{
   uint32_t *d = c->control, *p = c->control + 6;
   memset(c->control, 0, sizeof(c->control));
   d[0] = 0x48534b44u; /* DKSH */
   d[1] = 24;
   d[2] = MXW_CONTROL_SIZE;
   d[3] = code_size;
   d[4] = 24;
   d[5] = 1;
   p[0] = c->p.stage == 4 ? 1u : 0u;
   p[1] = 0x30;                              /* where the shader's header is */
   p[2] = c->gprs < 4 ? 4 : c->gprs;
   p[5] = ((c->local_bytes + 15u) & ~15u) * 32u;
   if (c->p.stage == 4)
   {
      /* as uam gives them: param_d8 and param_65b */
      p[11] = 0x087f6080u;
      p[12] = c->writes_depth ? 0x11u : 0u;
      if (c->colors >= 3 && !c->writes_depth)
         p[11] = 0x20806080u;
   }
}

int mxw_from_spirv(void *scratch, const uint32_t *spv, unsigned words,
      const mxw_bindings *b, mxw_shader *out)
{
   mxw_ctx *c = (mxw_ctx*)scratch;
   uint32_t bytes, whole;

   memset(c, 0, offsetof(mxw_ctx, p));
   c->b = b;
   if (spvp_parse(&c->p, spv, words))
      return -1;
   if (c->p.stage != 0 && c->p.stage != 4)
   {
      MXW_FAIL(c);
      return -1;
   }
   memset(c->val, 0, c->p.bound * sizeof(c->val[0]));
   memset(c->ptr, 0, c->p.bound * sizeof(c->ptr[0]));
   memset(c->var_reg, 0, c->p.bound * sizeof(c->var_reg[0]));
   memset(c->var_mem, 0, c->p.bound * sizeof(c->var_mem[0]));

   translate(c);
   if (c->overflow)
      return -1;
   compact(c);
   out->mxw_instructions = c->n_ins;
   schedule(c);
   put_code(c);
   if (c->overflow)
      return -1;
   put_header(c);
   bytes = c->code_words * 4;
   whole = (bytes + MXW_ALIGN - 1) & ~(MXW_ALIGN - 1);
   if (whole > sizeof(c->out))
   {
      MXW_FAIL(c);
      return -1;
   }
   memset((uint8_t*)c->out + bytes, 0, whole - bytes);
   put_control(c, whole);
   out->mxw_control      = (const uint8_t*)c->control;
   out->mxw_code         = (const uint8_t*)c->out;
   out->mxw_code_size    = whole;
   out->mxw_warp_scratch = c->control[6 + 5];
   out->mxw_gprs         = c->control[6 + 2];
   out->mxw_textures     = c->textures;
   out->mxw_images       = c->images;
   return 0;
}
