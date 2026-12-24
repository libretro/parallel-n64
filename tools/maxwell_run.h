#ifndef MAXWELL_RUN_H
#define MAXWELL_RUN_H

/* An interpreter of Maxwell machine code (GM20B), for the tests of what
 * spv_maxwell.c writes. Written from the encodings, not from the
 * translator: it runs what uam makes too (test_maxwell_shaders.c,
 * --reference), which is how it is itself tested.
 *
 * It runs MXR_LANES of them side by side: one, or the four pixels of a
 * quad, whose derivatives are then real. With MXR_CHECK it holds the code
 * to what the GPU leaves to the compiler: a result read, or written over,
 * before the cycles given or the barrier waited for allow it is an error
 * (mxr_broken_), as is a register never written.
 *
 * Included once, with these defined before:
 *   MXR_CONST(slot, offset)            a word of a constant buffer
 *   MXR_ATTR(lane, address, mode)      a float of the inputs, a[], IPA's mode
 *   MXR_SAMPLE(mask, unit, uv, mode, lod, rgba)
 *                                      a texture for the lanes in mask:
 *                                      uv[lane][2], mode 0 implicit, 1 level
 *                                      zero, 3 lod[lane]; rgba[lane][4]
 *   MXR_FETCH(unit, x, y, level, out)  a texel's four words
 *   MXR_SIZE(unit, level, out)         two ints
 *   MXR_LOAD(image, x, y), MXR_STORE(lane, image, x, y, rgba)
 *   MXR_SLOPE(value, along_y)          one lane: the pixel across's, less it
 *   MXR_SINE(x)
 * C89. */

#define MXR_STACK 64
#define MXR_MAX_OPS 12288

enum
{
   MX_BAD = 0, MX_NOP, MX_MOV, MX_FADD, MX_FMUL, MX_FFMA, MX_FMNMX, MX_FSET, MX_FSETP, MX_ISET, MX_ISETP, MX_PSETP,
   MX_SEL, MX_IADD, MX_IMUL, MX_IMAD, MX_SHL, MX_SHR, MX_BFE, MX_LOP, MX_RRO, MX_MUFU, MX_F2F, MX_F2I, MX_I2F, MX_IPA,
   MX_ALD, MX_AST, MX_LDC, MX_LDG, MX_LDL, MX_STL, MX_TEX, MX_TLD, MX_TEXS, MX_TLDS, MX_TXQ, MX_SULD, MX_SUST,
   MX_SHFL, MX_FSWZADD, MX_SSY, MX_SYNC, MX_BRA, MX_KIL, MX_EXIT
};

/* an instruction taken apart */
typedef struct mxr_op
{
   uint8_t  code, d, ra, rb, rc;
   uint8_t  b_kind;        /* 0 a register, 1 a constant buffer's word, 2 an immediate */
   uint8_t  c_kind;        /* the third operand: 0 rc, 1 the constant buffer's word */
   uint8_t  slot;
   uint8_t  na, nb, nc, aa, ab, sat;
   uint8_t  cond, join, p0, p1, pa, pa_inv, pb, pb_inv, pc, pc_inv, as_float;
   uint8_t  guard, guard_inv;
   uint8_t  n;             /* how many registers */
   uint8_t  func, mode, mask, unit, d1;
   uint8_t  stall, wr, rd, wait;
   uint32_t value;         /* immediate, or an offset or address */
   int32_t  target;        /* an instruction's number */
   uint32_t lo, hi, at;
} mxr_op;

typedef union mxr_word { float f; int32_t i; uint32_t u; } mxr_word;

typedef struct mxr_lane
{
   mxr_word r[256];
   uint8_t  p[8];
   int32_t  pc;
   int      depth, gone;   /* gone: 1 killed, 2 at its end */
   int32_t  stack[MXR_STACK];
   float    out[256];
   uint8_t  wrote[256];
   mxr_word local[1024];
} mxr_lane;

static mxr_lane mxr_lane_[MXR_LANES];
static char     mxr_broken_[160];
static const mxr_op *mxr_at_;

static void mxr_break(const char *why, unsigned reg)
{
   if (!mxr_broken_[0])
      sprintf(mxr_broken_, "%s (%u) at 0x%x", why, reg, mxr_at_ ? (unsigned)mxr_at_->at : 0u);
}

/* ---- what the compiler answers for ---- */
#ifdef MXR_CHECK
static uint8_t  mxr_set_[256];
static uint32_t mxr_ready_[256], mxr_pready_[8], mxr_cycle_;
static uint8_t  mxr_wbar_[256], mxr_rbar_[256];

static void mxr_check_start(void)
{
   memset(mxr_set_, 0, sizeof(mxr_set_));
   memset(mxr_ready_, 0, sizeof(mxr_ready_));
   memset(mxr_pready_, 0, sizeof(mxr_pready_));
   memset(mxr_wbar_, 7, sizeof(mxr_wbar_));
   memset(mxr_rbar_, 7, sizeof(mxr_rbar_));
   mxr_cycle_ = 1;
}

static void mxr_check_wait(unsigned wait)
{
   unsigned k;
   if (wait)
      for (k = 0; k < 256; k++)
      {
         if (mxr_wbar_[k] < 6 && (wait & (1u << mxr_wbar_[k])))
            mxr_wbar_[k] = 7;
         if (mxr_rbar_[k] != 7 && (mxr_rbar_[k] & 7) < 6 && (wait & (1u << (mxr_rbar_[k] & 7))))
            mxr_rbar_[k] = 7;
      }
}

static void mxr_check_read(unsigned r)
{
   if (!mxr_set_[r])
      mxr_break("a register read, never written", r);
   if (mxr_wbar_[r] != 7)
      mxr_break("a register read behind its barrier", r);
   if (mxr_ready_[r] > mxr_cycle_)
      mxr_break("a register read too early", r);
}

/* @lat: cycles, 0 behind barrier @bar */
static void mxr_check_write(unsigned r, unsigned lat, unsigned bar)
{
   if (mxr_wbar_[r] != 7 && mxr_wbar_[r] != bar)
      mxr_break("a register written while a result for it is on its way", r);
   if (mxr_rbar_[r] != 7)
      mxr_break("a register written while it is still to be read", r);
   if (mxr_ready_[r] > mxr_cycle_ + (lat ? lat : 1))
      mxr_break("a register written too early", r);
   if (!lat && bar == 7)
      mxr_break("a result of unknown time with no barrier", r);
   mxr_set_[r]   = 1;
   mxr_ready_[r] = lat ? mxr_cycle_ + lat : 0;
   mxr_wbar_[r]  = (uint8_t)(lat ? 7 : bar);
}

/* the registers a reader of unknown time reads, for its barrier. With none
 * it is done with them when its result is there, and where it has no
 * result, never: 8 and up */
static void mxr_check_later(unsigned r, unsigned n, const mxr_op *o)
{
   unsigned k;
   if (r != 255)
      for (k = 0; k < n; k++)
         mxr_rbar_[r + k] = (uint8_t)(o->rd != 7 ? o->rd : 8 + o->wr);
}

static void mxr_check_pred(unsigned p)
{
   if (p != 7 && mxr_pready_[p] > mxr_cycle_)
      mxr_break("a predicate read too early", p);
}
#define mxr_check_pred_set(p) (mxr_pready_[p] = mxr_cycle_ + 13)
#else
#define mxr_check_start()
#define mxr_check_wait(wait)
#define mxr_check_read(r)
#define mxr_check_write(r, lat, bar)
#define mxr_check_later(r, n, o)
#define mxr_check_pred(p)
#define mxr_check_pred_set(p)
#endif

/* ---- taking apart ---- */

static uint32_t mxr_bits(const uint32_t *w, unsigned pos, unsigned len)
{
   uint32_t v = pos < 32 ? w[0] >> pos : w[1] >> (pos - 32);
   if (pos < 32 && pos + len > 32)
      v |= w[1] << (32 - pos);
   return len >= 32 ? v : v & ((1u << len) - 1u);
}

/* the second operand of the forms that differ by it */
static void mxr_operand_b(const uint32_t *w, mxr_op *o, int is_float)
{
   unsigned top = w[1] >> 28;
   if (top == 5)
      o->rb = (uint8_t)mxr_bits(w, 0x14, 8);
   else if (top == 4)
   {
      o->b_kind = 1;
      o->slot   = (uint8_t)mxr_bits(w, 0x22, 5);
      o->value  = mxr_bits(w, 0x14, 14) << 2;
   }
   else
   {
      o->b_kind = 2;
      o->value  = mxr_bits(w, 0x14, 19) | mxr_bits(w, 56, 1) << 19;
      if (is_float)
         o->value <<= 12;
      else if (o->value & 0x80000u)
         o->value |= 0xfff00000u;
   }
}

#define MXR_IS(mask, v) ((hi & (mask)) == (v))
#define MXR_FORMS(base) (MXR_IS(0xfff80000u, (base)) || MXR_IS(0xfff80000u, (base) - 0x10000000u) \
      || MXR_IS(0xfef80000u, (base) - 0x24000000u))
#define MXR_FORMS4(base, imm) (MXR_IS(0xfff00000u, (base)) || MXR_IS(0xfff00000u, (base) - 0x10000000u) \
      || MXR_IS(0xfef00000u, (imm)))

static int32_t mxr_target(uint32_t at, uint32_t offset)
{
   uint32_t to;
   if (offset & 0x800000u)
      offset |= 0xff000000u;
   to = at + 8 + offset;
   if (!(to & 0x1f))
      to += 8; /* the word of waits */
   return (int32_t)(to / 32 * 3 + (to % 32) / 8 - 1);
}

static void mxr_take_apart(const uint32_t *w, const uint32_t *s, uint32_t at, mxr_op *o)
{
   const uint32_t hi = w[1];
   const unsigned slot = (at & 0x1f) / 8 - 1;
   const uint32_t sched = slot == 0 ? s[0] & 0x1fffffu
      : slot == 1 ? (s[0] >> 21 | s[1] << 11) & 0x1fffffu : (s[1] >> 10) & 0x1fffffu;
   static const uint8_t many[8] = { 1, 1, 1, 1, 1, 2, 4, 1 };

   memset(o, 0, sizeof(*o));
   o->lo = w[0];
   o->hi = hi;
   o->at = at;
   o->stall = sched & 15u;
   o->wr    = (sched >> 5) & 7u;
   o->rd    = (sched >> 8) & 7u;
   o->wait  = (sched >> 11) & 63u;
   o->guard     = (uint8_t)mxr_bits(w, 16, 3);
   o->guard_inv = (uint8_t)mxr_bits(w, 19, 1);
   o->d  = (uint8_t)mxr_bits(w, 0, 8);
   o->ra = (uint8_t)mxr_bits(w, 8, 8);
   o->rb = o->rc = 255;
   o->p0 = o->p1 = o->pa = o->pb = o->pc = 7;

#define F(pos, len) ((uint8_t)mxr_bits(w, pos, len))
   if (MXR_FORMS(0x5c980000u))
   {
      o->code = MX_MOV;
      mxr_operand_b(w, o, 0);
   }
   else if (MXR_IS(0xfff00000u, 0x01000000u))
   {
      o->code = MX_MOV;
      o->b_kind = 2;
      o->value  = mxr_bits(w, 0x14, 32);
   }
   else if (MXR_FORMS(0x5c580000u))
   {
      o->code = MX_FADD;
      mxr_operand_b(w, o, 1);
      o->sat = F(0x32, 1); o->ab = F(0x31, 1); o->na = F(0x30, 1); o->aa = F(0x2e, 1); o->nb = F(0x2d, 1);
   }
   else if (MXR_IS(0xfc000000u, 0x08000000u))
   {
      o->code = MX_FADD;
      o->b_kind = 2;
      o->value  = mxr_bits(w, 0x14, 32);
      o->ab = F(0x39, 1); o->na = F(0x38, 1); o->aa = F(0x36, 1); o->nb = F(0x35, 1);
   }
   else if (MXR_FORMS(0x5c680000u))
   {
      o->code = MX_FMUL;
      mxr_operand_b(w, o, 1);
      o->mode = F(0x29, 3); o->na = F(0x30, 1); o->sat = F(0x32, 1);
   }
   else if (MXR_IS(0xff000000u, 0x1e000000u))
   {
      o->code = MX_FMUL;
      o->b_kind = 2;
      o->value  = mxr_bits(w, 0x14, 32);
      o->sat = F(0x37, 1);
   }
   else if (MXR_IS(0xff800000u, 0x51800000u))
   {
      o->code = MX_FFMA;
      o->rb = F(0x27, 8);
      o->c_kind = 1;
      o->slot  = F(0x22, 5);
      o->value = mxr_bits(w, 0x14, 14) << 2;
      o->na = F(0x30, 1); o->nc = F(0x31, 1); o->sat = F(0x32, 1);
   }
   else if (MXR_IS(0xff800000u, 0x59800000u) || MXR_IS(0xff800000u, 0x49800000u) || MXR_IS(0xfe800000u, 0x32800000u))
   {
      o->code = MX_FFMA;
      mxr_operand_b(w, o, 1);
      o->rc = F(0x27, 8);
      o->na = F(0x30, 1); o->nc = F(0x31, 1); o->sat = F(0x32, 1);
   }
   else if (MXR_IS(0xfc000000u, 0x0c000000u)) /* FFMA32I: adds to where it goes */
   {
      o->code = MX_FFMA;
      o->b_kind = 2;
      o->value  = mxr_bits(w, 0x14, 32);
      o->rc = o->d;
      o->na = F(0x38, 1); o->nc = F(0x39, 1); o->sat = F(0x37, 1);
   }
   else if (MXR_FORMS(0x5c600000u))
   {
      o->code = MX_FMNMX;
      mxr_operand_b(w, o, 1);
      o->ab = F(0x31, 1); o->na = F(0x30, 1); o->aa = F(0x2e, 1); o->nb = F(0x2d, 1);
      o->pc = F(0x27, 3); o->pc_inv = F(0x2a, 1);
   }
   else if (MXR_IS(0xff000000u, 0x58000000u) || MXR_IS(0xfe000000u, 0x48000000u) || MXR_IS(0xfe000000u, 0x30000000u))
   {
      o->code = MX_FSET;
      mxr_operand_b(w, o, 1);
      o->aa = F(0x36, 1); o->nb = F(0x35, 1); o->as_float = F(0x34, 1); o->cond = F(0x30, 4); o->ab = F(0x2c, 1);
      o->na = F(0x2b, 1); o->join = F(0x2d, 2); o->pc = F(0x27, 3); o->pc_inv = F(0x2a, 1);
   }
   else if (MXR_FORMS4(0x5bb00000u, 0x36b00000u))
   {
      o->code = MX_FSETP;
      mxr_operand_b(w, o, 1);
      o->cond = F(0x30, 4); o->ab = F(0x2c, 1); o->na = F(0x2b, 1); o->aa = F(0x07, 1); o->nb = F(0x06, 1);
      o->p0 = F(3, 3); o->p1 = F(0, 3); o->join = F(0x2d, 2); o->pc = F(0x27, 3); o->pc_inv = F(0x2a, 1);
   }
   else if (MXR_FORMS4(0x5b600000u, 0x36600000u))
   {
      o->code = MX_ISETP;
      mxr_operand_b(w, o, 0);
      o->cond = F(0x31, 3); o->mode = F(0x30, 1);
      o->p0 = F(3, 3); o->p1 = F(0, 3); o->join = F(0x2d, 2); o->pc = F(0x27, 3); o->pc_inv = F(0x2a, 1);
   }
   else if (MXR_FORMS4(0x5b500000u, 0x36500000u))
   {
      o->code = MX_ISET;
      mxr_operand_b(w, o, 0);
      o->cond = F(0x31, 3); o->mode = F(0x30, 1); o->as_float = F(0x2c, 1);
      o->join = F(0x2d, 2); o->pc = F(0x27, 3); o->pc_inv = F(0x2a, 1);
   }
   else if (MXR_IS(0xfff80000u, 0x50900000u))
   {
      o->code = MX_PSETP;
      o->pa = F(0x0c, 3); o->pa_inv = F(0x0f, 1); o->pb = F(0x1d, 3); o->pb_inv = F(0x20, 1); o->mode = F(0x18, 2);
      o->p0 = F(3, 3); o->p1 = F(0, 3); o->join = F(0x2d, 2); o->pc = F(0x27, 3); o->pc_inv = F(0x2a, 1);
   }
   else if (MXR_FORMS(0x5ca00000u))
   {
      o->code = MX_SEL;
      mxr_operand_b(w, o, 0);
      o->pc = F(0x27, 3); o->pc_inv = F(0x2a, 1);
   }
   else if (MXR_FORMS(0x5c100000u))
   {
      o->code = MX_IADD;
      mxr_operand_b(w, o, 0);
      o->na = F(0x31, 1); o->nb = F(0x30, 1);
   }
   else if (MXR_FORMS(0x5c380000u))
   {
      o->code = MX_IMUL;
      mxr_operand_b(w, o, 0);
      if (F(0x27, 1))
         o->code = MX_BAD;
   }
   else if (MXR_IS(0xff800000u, 0x5a000000u) || MXR_IS(0xff800000u, 0x4a000000u) || MXR_IS(0xfe800000u, 0x34000000u))
   {
      o->code = MX_IMAD;
      mxr_operand_b(w, o, 0);
      o->rc = F(0x27, 8); o->na = F(0x33, 1); o->nc = F(0x34, 1);
   }
   else if (MXR_FORMS(0x5c480000u))
   {
      o->code = MX_SHL;
      mxr_operand_b(w, o, 0);
   }
   else if (MXR_FORMS(0x5c280000u))
   {
      o->code = MX_SHR;
      mxr_operand_b(w, o, 0);
      o->mode = F(0x30, 1);
   }
   else if (MXR_FORMS(0x5c000000u))
   {
      o->code = MX_BFE;
      mxr_operand_b(w, o, 0);
      o->mode = F(0x30, 1);
   }
   else if (MXR_FORMS(0x5c400000u))
   {
      o->code = MX_LOP;
      mxr_operand_b(w, o, 0);
      o->func = F(0x29, 2); o->mode = F(0x2c, 2); o->na = F(0x27, 1); o->nb = F(0x28, 1); o->p0 = F(0x30, 3);
   }
   else if (MXR_IS(0xfc000000u, 0x04000000u))
   {
      o->code = MX_LOP;
      o->b_kind = 2;
      o->value  = mxr_bits(w, 0x14, 32);
      o->func = F(0x35, 2); o->na = F(0x37, 1); o->nb = F(0x38, 1);
   }
   else if (MXR_FORMS(0x5c900000u))
   {
      o->code = MX_RRO;
      mxr_operand_b(w, o, 1);
      o->ab = F(0x31, 1); o->nb = F(0x2d, 1);
   }
   else if (MXR_IS(0xfff80000u, 0x50800000u))
   {
      o->code = MX_MUFU;
      o->aa = F(0x2e, 1); o->na = F(0x30, 1); o->func = F(0x14, 4); o->sat = F(0x32, 1);
   }
   else if (MXR_FORMS(0x5ca80000u))
   {
      o->code = MX_F2F;
      mxr_operand_b(w, o, 1);
      o->ab = F(0x31, 1); o->nb = F(0x2d, 1); o->sat = F(0x32, 1); o->func = F(0x27, 2); o->mode = F(0x2a, 1);
      if (F(8, 4) != 10)
         o->code = MX_BAD;
   }
   else if (MXR_FORMS(0x5cb00000u))
   {
      o->code = MX_F2I;
      mxr_operand_b(w, o, 1);
      o->ab = F(0x31, 1); o->nb = F(0x2d, 1); o->func = F(0x27, 2);
      if (F(8, 4) != 10)
         o->code = MX_BAD;
   }
   else if (MXR_FORMS(0x5cb80000u))
   {
      o->code = MX_I2F;
      mxr_operand_b(w, o, 0);
      o->ab = F(0x31, 1); o->nb = F(0x2d, 1); o->mode = F(0x0d, 1);
   }
   else if (MXR_IS(0xff000000u, 0xe0000000u))
   {
      o->code = MX_IPA;
      o->value = mxr_bits(w, 0x1c, 10);
      o->mode = F(0x36, 2); o->rb = F(0x14, 8); o->sat = F(0x33, 1);
   }
   else if (MXR_IS(0xfff80000u, 0xefd80000u) || MXR_IS(0xfff80000u, 0xeff00000u))
   {
      o->code = MXR_IS(0xfff80000u, 0xefd80000u) ? MX_ALD : MX_AST;
      o->value = mxr_bits(w, 0x14, 10);
      o->n = (uint8_t)(F(0x2f, 2) + 1);
   }
   else if (MXR_IS(0xfff80000u, 0xef900000u))
   {
      o->code = MX_LDC;
      o->value = mxr_bits(w, 0x14, 16);
      o->slot = F(0x24, 5); o->n = many[F(0x30, 3)];
   }
   else if (MXR_IS(0xfff80000u, 0xeed00000u) || MXR_IS(0xfff80000u, 0xef400000u) || MXR_IS(0xfff80000u, 0xef500000u))
   {
      o->code = MXR_IS(0xfff80000u, 0xeed00000u) ? MX_LDG : MXR_IS(0xfff80000u, 0xef400000u) ? MX_LDL : MX_STL;
      o->value = mxr_bits(w, 0x14, 24);
      if (o->value & 0x800000u)
         o->value |= 0xff000000u;
      o->n = many[F(0x30, 3)];
   }
   else if (MXR_IS(0xfc380000u, 0xc0380000u) || MXR_IS(0xff380000u, 0xdc380000u))
   {
      o->code = MXR_IS(0xff380000u, 0xdc380000u) ? MX_TLD : MX_TEX;
      o->unit = (uint8_t)(mxr_bits(w, 0x24, 13) - 0x1a4u);
      o->mode = F(0x37, o->code == MX_TLD ? 1 : 2); o->rb = F(0x14, 8); o->mask = F(0x1f, 4);
      if (F(0x1d, 2) != 1 || F(0x32, 1) || F(0x1c, 1) || F(0x23, 1) || o->unit >= 32)
         o->code = MX_BAD;
   }
   else if (MXR_IS(0xf6000000u, 0xd0000000u) || MXR_IS(0xf6000000u, 0xd2000000u))
   {
      static const uint8_t masks[2][8] = { { 1, 2, 4, 8, 3, 9, 10, 12 }, { 7, 11, 13, 14, 15, 0, 0, 0 } };
      o->code = MXR_IS(0xf6000000u, 0xd2000000u) ? MX_TLDS : MX_TEXS;
      o->unit = (uint8_t)(mxr_bits(w, 0x24, 13) - 0x1a4u);
      o->mode = F(0x35, 4); o->rb = F(0x14, 8); o->d1 = F(0x1c, 8);
      o->mask = masks[o->d1 != 255][F(0x32, 3)];
   }
   else if (MXR_IS(0xfff80000u, 0xdf480000u))
   {
      o->code = F(0x16, 6) == 1 ? MX_TXQ : MX_BAD;
      o->unit = (uint8_t)(mxr_bits(w, 0x24, 13) - 0x1a4u);
      o->mask = F(0x1f, 4);
   }
   else if (MXR_IS(0xffe00000u, 0xeb000000u) || MXR_IS(0xffe00000u, 0xeb200000u))
   {
      int load = MXR_IS(0xffe00000u, 0xeb000000u);
      o->code = load ? MX_SULD : MX_SUST;
      o->unit = (uint8_t)(mxr_bits(w, 0x24, 13) - 0x1c4u);
      if (!F(0x33, 1) || o->unit >= 8 || F(0x20, 4) != 6 || (load ? !F(0x34, 1) || F(0x14, 3) != 4 : F(0x34, 1) || F(0x14, 4) != 15))
         o->code = MX_BAD;
   }
   else if (MXR_IS(0xfff80000u, 0xef100000u))
   {
      o->code = MX_SHFL;
      o->mode = F(0x14, 5);
      if (F(0x1c, 2) != 3 || F(0x1e, 2) != 3 || (o->mode != 1 && o->mode != 2) || mxr_bits(w, 0x22, 13) != 0x1c03)
         o->code = MX_BAD;
   }
   else if (MXR_IS(0xfff80000u, 0x50f80000u))
   {
      o->code = MX_FSWZADD;
      o->rb = F(0x14, 8); o->mask = F(0x1c, 8);
   }
   else if (MXR_IS(0xfff00000u, 0xe2900000u))
   {
      /* (it has no guard: nothing where the others have theirs) */
      o->code = o->guard || o->guard_inv ? MX_BAD : MX_SSY;
      o->guard = 7;
      o->target = mxr_target(at, mxr_bits(w, 0x14, 24));
   }
   else if (MXR_IS(0xfff80000u, 0xf0f80000u))
      o->code = MX_SYNC;
   else if (MXR_IS(0xfff00000u, 0xe2400000u))
   {
      o->code = MX_BRA;
      o->target = mxr_target(at, mxr_bits(w, 0x14, 24));
   }
   else if (MXR_IS(0xfff00000u, 0xe3300000u))
      o->code = MX_KIL;
   else if (MXR_IS(0xfff00000u, 0xe3000000u))
      o->code = MX_EXIT;
   else if (MXR_IS(0xfff80000u, 0x50b00000u))
      o->code = MX_NOP;
#undef F
}

/* A DKSH's code section, taken apart into @ops; how many. 0: too many */
static unsigned mxr_program(const uint32_t *section, uint32_t bytes, mxr_op *ops)
{
   const uint32_t *code = section + 0x80 / 4;
   uint32_t at, n = 0;
   bytes -= 0x80;
   for (at = 0; at + 32 <= bytes; at += 32)
   {
      unsigned k;
      if (n + 3 > MXR_MAX_OPS)
         return 0;
      for (k = 1; k < 4; k++)
         mxr_take_apart(code + at / 4 + 2 * k, code + at / 4, at + 8 * k, &ops[n++]);
   }
   return n;
}

/* ---- running ---- */

static mxr_word mxr_read(const mxr_lane *l, unsigned r)
{
   mxr_word z;
   z.u = 0;
   if (r == 255)
      return z;
   mxr_check_read(r);
   return l->r[r];
}

static void mxr_write(mxr_lane *l, unsigned r, mxr_word v, unsigned lat, const mxr_op *o)
{
   (void)lat;
   (void)o;
   if (r == 255)
      return;
   mxr_check_write(r, lat, o->wr);
   l->r[r] = v;
}

static int mxr_pred(const mxr_lane *l, unsigned p, unsigned inv)
{
   mxr_check_pred(p);
   return (p == 7 ? 1 : l->p[p]) ^ (int)inv;
}

static void mxr_set_pred(mxr_lane *l, unsigned p, int v)
{
   if (p == 7)
      return;
   l->p[p] = (uint8_t)(v != 0);
   mxr_check_pred_set(p);
}

static float mxr_mod(float f, unsigned absolute, unsigned neg)
{
   if (absolute)
      f = (float)fabs(f);
   return neg ? -f : f;
}

static float mxr_sat(float f, unsigned on) { return !on ? f : f > 1.0f ? 1.0f : (f > 0.0f ? f : 0.0f); }

static int mxr_cmp_f(unsigned c, float a, float b)
{
   if (!(a == a) || !(b == b))
      return (c & 8) != 0;
   return ((c & 1) && a < b) || ((c & 2) && a == b) || ((c & 4) && a > b);
}

static int mxr_cmp_i(unsigned c, mxr_word a, mxr_word b, unsigned is_signed)
{
   int lt = is_signed ? a.i < b.i : a.u < b.u, eq = a.u == b.u;
   return ((c & 1) && lt) || ((c & 2) && eq) || ((c & 4) && !lt && !eq);
}

static int mxr_join(unsigned op, int a, int b) { return op == 0 ? (a & b) : op == 1 ? (a | b) : (a ^ b); }

static float mxr_round(float x, unsigned way)
{
   switch (way)
   {
      case 1: return (float)floor(x);
      case 2: return (float)ceil(x);
      case 3: return (float)(x < 0.0f ? ceil(x) : floor(x));
      default: break;
   }
   return (float)floor(x + 0.5f);
}

static mxr_word mxr_b(const mxr_lane *l, const mxr_op *o)
{
   mxr_word v;
   if (o->b_kind == 0)
      return mxr_read(l, o->rb);
   if (o->b_kind == 1)
   {
      v.u = MXR_CONST(o->slot, o->value);
      return v;
   }
   v.u = o->value;
   return v;
}

static void mxr_row(unsigned r, unsigned n)
{
   if (n > 1 && r != 255 && r % (n == 2 ? 2 : 4))
      mxr_break("registers in a row that are not aligned", r);
}

static void mxr_four(mxr_lane *l, const mxr_op *o, const mxr_word *four)
{
   unsigned k, n = 0;
   int two = o->code == MX_TEXS || o->code == MX_TLDS;
   if (!two)
      mxr_row(o->d, 4);
   for (k = 0; k < 4; k++)
      if (o->mask & (1u << k))
      {
         /* TEXS and TLDS give two registers, then two more elsewhere */
         if (two && n >= 2)
            mxr_write(l, o->d1 == 255 ? 255u : o->d1 + n - 2u, four[k], 0, o);
         else
            mxr_write(l, o->d == 255 ? 255u : o->d + n, four[k], 0, o);
         n++;
      }
}

/* those of one lane alone; the rest is in mxr_together */
static void mxr_one(mxr_lane *l, unsigned lane, const mxr_op *o)
{
   mxr_word a, b, c, v;
   unsigned k;
   int t, q;
   (void)lane;
   a.u = b.u = c.u = v.u = 0;
   switch (o->code)
   {
      case MX_NOP: return;
      case MX_MOV: mxr_write(l, o->d, mxr_b(l, o), 6, o); return;
      case MX_FADD:
         a = mxr_read(l, o->ra);
         b = mxr_b(l, o);
         v.f = mxr_sat(mxr_mod(a.f, o->aa, o->na) + mxr_mod(b.f, o->ab, o->nb), o->sat);
         mxr_write(l, o->d, v, 6, o);
         return;
      case MX_FMUL:
      {
         static const float scales[8] = { 1.f, 0.5f, 0.25f, 0.125f, 8.f, 4.f, 2.f, 1.f };
         a = mxr_read(l, o->ra);
         b = mxr_b(l, o);
         v.f = a.f * b.f * scales[o->mode];
         v.f = mxr_sat(o->na ? -v.f : v.f, o->sat);
         mxr_write(l, o->d, v, 6, o);
         return;
      }
      case MX_FFMA:
         a = mxr_read(l, o->ra);
         b = o->c_kind ? mxr_read(l, o->rb) : mxr_b(l, o);
         if (o->c_kind)
            c.u = MXR_CONST(o->slot, o->value);
         else
            c = mxr_read(l, o->rc);
         v.f = mxr_sat((o->na ? -a.f : a.f) * b.f + (o->nc ? -c.f : c.f), o->sat);
         mxr_write(l, o->d, v, 6, o);
         return;
      case MX_FMNMX:
      {
         float x, y;
         a = mxr_read(l, o->ra);
         b = mxr_b(l, o);
         x = mxr_mod(a.f, o->aa, o->na);
         y = mxr_mod(b.f, o->ab, o->nb);
         /* the smaller where the predicate says so */
         if (mxr_pred(l, o->pc, o->pc_inv))
            v.f = !(x == x) ? y : (!(y == y) || x < y ? x : y);
         else
            v.f = !(x == x) ? y : (!(y == y) || x > y ? x : y);
         mxr_write(l, o->d, v, 6, o);
         return;
      }
      case MX_FSET: case MX_FSETP: case MX_ISET: case MX_ISETP:
         a = mxr_read(l, o->ra);
         b = mxr_b(l, o);
         t = o->code == MX_FSET || o->code == MX_FSETP
            ? mxr_cmp_f(o->cond, mxr_mod(a.f, o->aa, o->na), mxr_mod(b.f, o->ab, o->nb)) : mxr_cmp_i(o->cond, a, b, o->mode);
         q = mxr_pred(l, o->pc, o->pc_inv);
         if (o->code == MX_FSETP || o->code == MX_ISETP)
         {
            mxr_set_pred(l, o->p0, mxr_join(o->join, t, q));
            mxr_set_pred(l, o->p1, mxr_join(o->join, !t, q));
            return;
         }
         v.u = mxr_join(o->join, t, q) ? (o->as_float ? 0x3f800000u : 0xffffffffu) : 0;
         mxr_write(l, o->d, v, 6, o);
         return;
      case MX_PSETP:
         t = mxr_join(o->mode, mxr_pred(l, o->pa, o->pa_inv), mxr_pred(l, o->pb, o->pb_inv));
         q = mxr_pred(l, o->pc, o->pc_inv);
         mxr_set_pred(l, o->p0, mxr_join(o->join, t, q));
         mxr_set_pred(l, o->p1, mxr_join(o->join, !t, q));
         return;
      case MX_SEL:
         a = mxr_read(l, o->ra);
         b = mxr_b(l, o);
         mxr_write(l, o->d, mxr_pred(l, o->pc, o->pc_inv) ? a : b, 6, o);
         return;
      case MX_IADD:
         a = mxr_read(l, o->ra);
         b = mxr_b(l, o);
         v.u = (o->na ? 0u - a.u : a.u) + (o->nb ? 0u - b.u : b.u);
         mxr_write(l, o->d, v, 6, o);
         return;
      case MX_IMUL: case MX_IMAD:
         a = mxr_read(l, o->ra);
         b = mxr_b(l, o);
         c = mxr_read(l, o->rc);
         v.u = (o->na ? 0u - a.u * b.u : a.u * b.u) + (o->nc ? 0u - c.u : c.u);
         mxr_write(l, o->d, v, 0, o);
         mxr_check_later(o->ra, 1, o);
         mxr_check_later(o->rb, 1, o);
         mxr_check_later(o->rc, 1, o);
         return;
      case MX_SHL:
         a = mxr_read(l, o->ra);
         b = mxr_b(l, o);
         v.u = b.u > 31 ? 0 : a.u << b.u;
         mxr_write(l, o->d, v, 6, o);
         return;
      case MX_SHR:
         a = mxr_read(l, o->ra);
         b = mxr_b(l, o);
         if (o->mode)
            v.i = a.i >> (b.u > 31 ? 31 : b.u);
         else
            v.u = b.u > 31 ? 0 : a.u >> b.u;
         mxr_write(l, o->d, v, 6, o);
         return;
      case MX_BFE:
      {
         unsigned from, len;
         a = mxr_read(l, o->ra);
         b = mxr_b(l, o);
         from = b.u & 0xffu;
         len  = (b.u >> 8) & 0xffu;
         v.u = from > 31 ? 0 : len >= 32 ? a.u >> from : (a.u >> from) & ((1u << len) - 1u);
         if (o->mode && len && len < 32 && (v.u & (1u << (len - 1))))
            v.u |= ~((1u << len) - 1u);
         mxr_write(l, o->d, v, 6, o);
         return;
      }
      case MX_LOP:
         a = mxr_read(l, o->ra);
         b = mxr_b(l, o);
         if (o->na)
            a.u = ~a.u;
         if (o->nb)
            b.u = ~b.u;
         v.u = o->func == 0 ? a.u & b.u : o->func == 1 ? a.u | b.u : o->func == 2 ? a.u ^ b.u : b.u;
         mxr_write(l, o->d, v, 6, o);
         mxr_set_pred(l, o->p0, o->mode == 2 ? v.u == 0 : v.u != 0);
         return;
      case MX_RRO: /* MUFU's argument, brought into its range: nothing here */
         b = mxr_b(l, o);
         v.f = mxr_mod(b.f, o->ab, o->nb);
         mxr_write(l, o->d, v, 6, o);
         return;
      case MX_MUFU:
      {
         float x;
         a = mxr_read(l, o->ra);
         x = mxr_mod(a.f, o->aa, o->na);
         switch (o->func)
         {
            case 1: v.f = MXR_SINE(x); break;
            case 2: v.f = (float)pow(2.0, x); break;
            case 3: v.f = (float)(log(x) / log(2.0)); break;
            case 4: v.f = 1.0f / x; break;
            case 5: v.f = (float)(1.0 / sqrt(x)); break;
            case 8: v.f = (float)sqrt(x); break;
            default: mxr_break("a function not known", o->func); break;
         }
         v.f = mxr_sat(v.f, o->sat);
         mxr_write(l, o->d, v, 0, o);
         mxr_check_later(o->ra, 1, o);
         return;
      }
      case MX_F2F: case MX_F2I: case MX_I2F:
         b = mxr_b(l, o);
         if (o->code == MX_I2F)
            v.f = mxr_mod(o->mode ? (float)b.i : (float)b.u, o->ab, o->nb);
         else
         {
            float x = mxr_mod(b.f, o->ab, o->nb);
            if (o->code == MX_F2F)
               v.f = mxr_sat(o->mode ? mxr_round(x, o->func) : x, o->sat);
            else
            {
               x = mxr_round(x, o->func);
               v.i = !(x == x) ? 0 : x >= 2147483648.0f ? 0x7fffffff : x <= -2147483648.0f ? -0x7fffffff - 1 : (int32_t)x;
            }
         }
         mxr_write(l, o->d, v, 0, o);
         mxr_check_later(o->rb, 1, o);
         return;
      case MX_IPA:
         v.f = MXR_ATTR(lane, o->value, o->mode);
         if (o->rb != 255)
            v.f *= mxr_read(l, o->rb).f;
         v.f = mxr_sat(v.f, o->sat);
         mxr_write(l, o->d, v, 0, o);
         mxr_check_later(o->rb, 1, o);
         return;
      case MX_ALD:
         mxr_row(o->d, o->n);
         for (k = 0; k < o->n; k++)
         {
            v.f = MXR_ATTR(lane, o->value + 4 * k, 0);
            mxr_write(l, o->d + k, v, 0, o);
         }
         return;
      case MX_AST:
         mxr_row(o->d, o->n);
         for (k = 0; k < o->n; k++)
         {
            l->out[(o->value / 4 + k) & 255] = mxr_read(l, o->d == 255 ? 255u : o->d + k).f;
            l->wrote[(o->value / 4 + k) & 255] = 1;
         }
         mxr_check_later(o->d, o->n, o);
         return;
      case MX_LDC: case MX_LDG:
         a = mxr_read(l, o->ra);
         for (k = 0; k < o->n; k++)
         {
            /* (LDG: uam's push block, in its storage buffer) */
            v.u = MXR_CONST(o->code == MX_LDG ? 3 : o->slot, a.u + o->value + 4 * k);
            mxr_write(l, o->d + k, v, 0, o);
         }
         mxr_check_later(o->ra, 1, o);
         return;
      case MX_LDL: case MX_STL:
      {
         uint32_t at = mxr_read(l, o->ra).u + o->value;
         mxr_row(o->d, o->n);
         if (at % (4 * o->n) || at / 4 + o->n > sizeof(l->local) / sizeof(l->local[0]))
         {
            mxr_break("scratch memory out of range or not aligned", at);
            return;
         }
         for (k = 0; k < o->n; k++)
            if (o->code == MX_LDL)
               mxr_write(l, o->d + k, l->local[at / 4 + k], 0, o);
            else
               l->local[at / 4 + k] = mxr_read(l, o->d == 255 ? 255u : o->d + k);
         if (o->code == MX_STL)
            mxr_check_later(o->d, o->n, o);
         mxr_check_later(o->ra, 1, o);
         return;
      }
      case MX_TLD: case MX_TLDS:
      {
         mxr_word four[4], level;
         int long_ = o->code == MX_TLD || o->mode == 5;
         level.u = 0;
         a = mxr_read(l, o->ra);
         if (long_)
         {
            mxr_row(o->ra, 2);
            b = mxr_read(l, o->ra + 1u);
            if (o->code == MX_TLDS || o->mode)
               level = mxr_read(l, o->rb);
         }
         else
         {
            if (o->mode != 2)
               mxr_break("a TLDS not known", o->mode);
            b = mxr_read(l, o->rb);
         }
         MXR_FETCH(o->unit, a.i, b.i, level.i, four);
         mxr_four(l, o, four);
         mxr_check_later(o->ra, long_ ? 2 : 1, o);
         mxr_check_later(o->rb, 1, o);
         return;
      }
      case MX_TXQ:
      {
         int32_t size[2];
         unsigned n = 0;
         MXR_SIZE(o->unit, mxr_read(l, o->ra).i, size);
         for (k = 0; k < 2; k++)
            if (o->mask & (1u << k))
            {
               v.i = size[k];
               mxr_write(l, o->d + n++, v, 0, o);
            }
         mxr_check_later(o->ra, 1, o);
         return;
      }
      case MX_SULD:
         mxr_row(o->ra, 2);
         v.f = MXR_LOAD(o->unit, mxr_read(l, o->ra).i, mxr_read(l, o->ra + 1u).i);
         mxr_write(l, o->d, v, 0, o);
         mxr_check_later(o->ra, 2, o);
         return;
      case MX_SUST:
      {
         float rgba[4];
         mxr_row(o->ra, 2);
         mxr_row(o->d, 4);
         for (k = 0; k < 4; k++)
            rgba[k] = mxr_read(l, o->d + k).f;
         MXR_STORE(lane, o->unit, mxr_read(l, o->ra).i, mxr_read(l, o->ra + 1u).i, rgba);
         mxr_check_later(o->ra, 2, o);
         mxr_check_later(o->d, 4, o);
         return;
      }
      case MX_FSWZADD:
         a = mxr_read(l, o->ra);
         b = mxr_read(l, o->rb);
         switch ((o->mask >> (2 * (lane & 3))) & 3)
         {
            case 0: v.f = a.f + b.f; break;
            case 1: v.f = a.f - b.f; break;
            case 2: v.f = b.f - a.f; break;
            default: v.f = 0.0f; break;
         }
         mxr_write(l, o->d, v, 6, o);
         return;
      case MX_SSY:
         if (l->depth >= MXR_STACK)
            mxr_break("selections too deep", 0);
         else
            l->stack[l->depth++] = o->target;
         return;
      case MX_SYNC:
         if (!l->depth)
            mxr_break("a SYNC of nothing", 0);
         else
            l->pc = l->stack[--l->depth];
         return;
      case MX_BRA: l->pc = o->target; return;
      case MX_KIL: l->gone = 1; return;
      case MX_EXIT:
         if (l->depth)
            mxr_break("an end inside a selection", (unsigned)l->depth);
         l->gone = 2;
         return;
      default:
         break;
   }
   if (!mxr_broken_[0])
      sprintf(mxr_broken_, "an instruction not known, %08x %08x at 0x%x", (unsigned)o->hi, (unsigned)o->lo, (unsigned)o->at);
}

/* the ones a quad's pixels run together: @mask those there */
static void mxr_together(const mxr_op *o, unsigned mask)
{
   unsigned k, n;
   if (o->code == MX_SHFL)
   {
      mxr_word v[MXR_LANES];
      for (k = 0; k < MXR_LANES; k++)
         if (mask & (1u << k))
         {
            mxr_word a = mxr_read(&mxr_lane_[k], o->ra);
#if MXR_LANES == 4
            /* one that is not here has what it had */
            v[k] = mxr_lane_[k ^ o->mode].r[o->ra == 255 ? 0 : o->ra];
            if (o->ra == 255)
               v[k] = a;
#else
            v[k].f = a.f + MXR_SLOPE(a.f, o->mode == 2);
#endif
         }
      for (k = 0; k < MXR_LANES; k++)
         if (mask & (1u << k))
            mxr_write(&mxr_lane_[k], o->d, v[k], 0, o);
      mxr_check_later(o->ra, 1, o);
      return;
   }
   {
      /* TEX, TEXS */
      float uv[MXR_LANES][2], lod[MXR_LANES], rgba[MXR_LANES][4];
      int long_ = o->code == MX_TEX || o->mode == 3, mode = o->code == MX_TEX ? o->mode : o->mode == 1 ? 0 : o->mode == 2 ? 1 : 3;
      if (o->code == MX_TEXS && (o->mode < 1 || o->mode > 3))
         mxr_break("a TEXS not known", o->mode);
      if (long_)
         mxr_row(o->ra, 2);
      for (k = 0; k < MXR_LANES; k++)
      {
         /* (a pixel that is not here gives what it has, as the GPU does) */
         const mxr_lane *l = &mxr_lane_[k];
         const unsigned rv = long_ ? o->ra + 1u : o->rb;
         if (mask & (1u << k))
         {
            uv[k][0] = mxr_read(l, o->ra).f;
            uv[k][1] = mxr_read(l, rv).f;
            lod[k] = mode == 3 ? mxr_read(l, o->rb).f : 0.0f;
         }
         else
         {
            uv[k][0] = l->r[o->ra].f;
            uv[k][1] = l->r[rv].f;
            lod[k] = 0.0f;
         }
      }
      MXR_SAMPLE(mask, o->unit, uv, mode, lod, rgba);
      for (k = 0; k < MXR_LANES; k++)
         if (mask & (1u << k))
         {
            mxr_word four[4];
            for (n = 0; n < 4; n++)
               four[n].f = rgba[k][n];
            mxr_four(&mxr_lane_[k], o, four);
         }
      mxr_check_later(o->ra, long_ ? 2 : 1, o);
      mxr_check_later(o->rb, 1, o);
   }
}

/* Runs the lanes in @mask from the start to their ends. 0, or -1 where it
 * cannot be done: mxr_broken_ says why. Which were killed is in them. */
static int mxr_run(const mxr_op *ops, unsigned n, unsigned mask)
{
   unsigned k, steps = 0;
   mxr_broken_[0] = 0;
   mxr_at_ = NULL;
   mxr_check_start();
   for (k = 0; k < MXR_LANES; k++)
   {
      mxr_lane *l = &mxr_lane_[k];
      l->pc = l->depth = 0;
      l->gone = (mask & (1u << k)) ? 0 : 2;
      memset(l->p, 0, sizeof(l->p));
      memset(l->wrote, 0, sizeof(l->wrote));
   }
   for (;;)
   {
      int32_t pc = 0x7fffffff;
      unsigned here = 0, run = 0;
      const mxr_op *o;
      /* the code only goes forward: the ones behind catch up */
      for (k = 0; k < MXR_LANES; k++)
         if (!mxr_lane_[k].gone && mxr_lane_[k].pc < pc)
            pc = mxr_lane_[k].pc;
      if (pc == 0x7fffffff)
         return 0;
      if (pc < 0 || (unsigned)pc >= n || ++steps > 100000)
      {
         mxr_break("ran off the end", (unsigned)pc);
         return -1;
      }
      o = mxr_at_ = &ops[pc];
      for (k = 0; k < MXR_LANES; k++)
         if (!mxr_lane_[k].gone && mxr_lane_[k].pc == pc)
            here |= 1u << k;
      mxr_check_wait(o->wait);
      for (k = 0; k < MXR_LANES; k++)
         if (here & (1u << k))
         {
            mxr_lane_[k].pc++;
            if (mxr_pred(&mxr_lane_[k], o->guard, o->guard_inv))
               run |= 1u << k;
         }
      if (run && (o->code == MX_SHFL || o->code == MX_TEX || o->code == MX_TEXS))
         mxr_together(o, run);
      else
         for (k = 0; k < MXR_LANES; k++)
            if (run & (1u << k))
               mxr_one(&mxr_lane_[k], k, o);
#ifdef MXR_CHECK
      if (o->code == MX_EXIT && run)
         for (k = 0; k < 256; k++)
            if (mxr_wbar_[k] != 7)
               mxr_break("an end with a result on its way", k);
      mxr_cycle_ += o->stall;
#endif
      if (mxr_broken_[0])
         return -1;
   }
}

#endif
