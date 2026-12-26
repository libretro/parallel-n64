#ifndef SPVG_MODULE_H
#define SPVG_MODULE_H

/* A SPIR-V module of one function in SSA form, as spvg_dxil.c and
 * spvg_air.c read it before each writes what its API takes: ids, types,
 * constants (the specialization constants folded), variables and pointers.
 * For those two files to include, each with its own copy. C89.
 *
 * What it does not know makes it refuse (SPVG_REFUSE), and the source line
 * and the SPIR-V opcode it was at are kept. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "spvg_spec.h"

#define SPVG_MAX_IDS      65536
#define SPVG_MAX_POOL     (1u << 20)
#define SPVG_MAX_MEMBERS  4096
#define SPVG_MAX_VARS     128
#define SPVG_MAX_PTRS     16384
#define SPVG_MAX_PHIS     8192
#define SPVG_MAX_OFFSETS  4096

enum
{
   SPVG_K_NONE = 0, SPVG_K_TYPE, SPVG_K_CONST, SPVG_K_VAR, SPVG_K_VALUE, SPVG_K_PTR, SPVG_K_LABEL,
   SPVG_K_IMPORT, SPVG_K_IMAGE
};
enum
{
   SPVG_T_VOID = 0, SPVG_T_BOOL, SPVG_T_INT, SPVG_T_FLOAT, SPVG_T_VECTOR, SPVG_T_ARRAY, SPVG_T_RUNTIME_ARRAY,
   SPVG_T_STRUCT, SPVG_T_POINTER, SPVG_T_IMAGE, SPVG_T_SAMPLED_IMAGE, SPVG_T_SAMPLER, SPVG_T_FUNCTION
};
/* a scalar's class */
enum { SPVG_C_FLOAT = 0, SPVG_C_SINT, SPVG_C_UINT, SPVG_C_BOOL };
/* storage classes, as SPIR-V numbers them */
enum
{
   SPVG_SC_UNIFORM_CONSTANT = 0, SPVG_SC_INPUT = 1, SPVG_SC_UNIFORM = 2, SPVG_SC_OUTPUT = 3, SPVG_SC_WORKGROUP = 4,
   SPVG_SC_FUNCTION = 7, SPVG_SC_PUSH_CONSTANT = 9, SPVG_SC_STORAGE_BUFFER = 12
};
/* what a variable is here */
enum
{
   SPVG_V_NONE = 0, SPVG_V_RAW_BUFFER, SPVG_V_CBUFFER, SPVG_V_LOCAL, SPVG_V_BUILTIN, SPVG_V_IMAGE,
   SPVG_V_SHARED, /* a word the thread group shares */
   SPVG_V_INPUT   /* an element of a vertex or pixel shader's input signature */
};
/* what an output variable (a local until the function returns) is stored to */
enum { SPVG_OUT_NONE = 0, SPVG_OUT_ELEMENT, SPVG_OUT_POSITION };

typedef struct spvg_id
{
   uint8_t  kind;
   uint8_t  tkind;     /* a type's kind */
   uint8_t  scalar;    /* a type's scalar class, where all its scalars have one */
   uint8_t  sc;        /* a pointer type's storage class */
   uint32_t type;      /* a constant's, variable's, value's or pointer's type */
   uint32_t a;         /* type: element, pointee or sampled type; constant, value: its first
                        * scalar in the pool; label: its block; variable, image: its variable;
                        * pointer: its place in the pointer table */
   uint32_t n;         /* type: components, length or members */
   uint32_t scalars;   /* type: how many scalars it flattens to */
   uint32_t b;         /* array: its stride; struct: its first member; image: dimension,
                        * sampled << 8 and arrayed << 16; an id not yet defined: the
                        * variable it is loaded from, plus one (read_head) */
} spvg_id;

typedef struct spvg_deco
{
   uint16_t set, binding, builtin, spec;
   uint32_t stride;
   uint8_t  flags;     /* 1 set, 2 binding, 4 builtin, 8 spec id, 16 buffer block, 32 a struct
                        * whose first member is the position, 64 location, 128 flat */
   uint8_t  location;
} spvg_deco;

typedef struct spvg_member
{
   uint32_t type, offset;
} spvg_member;

typedef struct spvg_var
{
   uint32_t id, type;  /* the type it points to */
   uint8_t  what, shape, is_float;
   uint8_t  output;    /* SPVG_OUT_* */
   uint8_t  sampled;   /* a sampler reads it */
   uint8_t  element;   /* its signature element */
   uint16_t builtin;
   uint32_t handle;    /* a resource's handle; a local's array */
   uint32_t sampler;   /* a sampled image's sampler, where one reads it */
   unsigned array_type;
} spvg_var;

typedef struct spvg_ptr
{
   uint32_t var, type, offset;
   uint32_t dynamic;
   uint8_t  has_dynamic;
   uint8_t  rows_whole; /* every dynamic part is a multiple of 16 bytes */
} spvg_ptr;

typedef struct spvg_ctx
{
   const uint32_t *w;
   unsigned n;
   unsigned stage;               /* 0 vertex, 4 pixel, 5 compute */
   unsigned flags;
   uint32_t bound;
   int      refused_at;
   unsigned refused_op;
   unsigned at_op;
   const spvg_spec *specs;
   unsigned n_specs;
   uint32_t local_size[3];
   uint32_t group_size_id;       /* the constant decorated WorkgroupSize, or 0 */
   uint32_t glsl;
   unsigned code_begin, code_end;
   unsigned n_pool, n_members, n_vars, n_ptrs, n_phis, n_offsets, n_blocks;
   int      prologue_done;
   spvg_id  ids[SPVG_MAX_IDS];
   spvg_deco deco[SPVG_MAX_IDS];
   uint32_t pool[SPVG_MAX_POOL];
   spvg_member members[SPVG_MAX_MEMBERS];
   struct { uint32_t id, member, offset; } offsets[SPVG_MAX_OFFSETS];
   spvg_var vars[SPVG_MAX_VARS];
   spvg_ptr ptrs[SPVG_MAX_PTRS];
   struct { uint32_t word, first; } phis[SPVG_MAX_PHIS];
   /* the module being written follows */
} spvg_ctx;

#define SPVG_REFUSE(c) do { if (!(c)->refused_at) { (c)->refused_at = __LINE__; (c)->refused_op = (c)->at_op; } } while (0)
#define SPVG_OK(c)     (!(c)->refused_at)

/* ---- ids, types ---- */

static spvg_id *id_of(spvg_ctx *c, uint32_t id)
{
   if (id >= c->bound || id >= SPVG_MAX_IDS)
   {
      SPVG_REFUSE(c);
      return &c->ids[0];
   }
   return &c->ids[id];
}

static spvg_id *type_of(spvg_ctx *c, uint32_t id)
{
   spvg_id *t = id_of(c, id);
   if (t->kind != SPVG_K_TYPE)
   {
      SPVG_REFUSE(c);
      return &c->ids[0];
   }
   return t;
}

static uint32_t pool_take(spvg_ctx *c, unsigned count)
{
   uint32_t at = c->n_pool;
   if (c->n_pool + count > SPVG_MAX_POOL)
   {
      SPVG_REFUSE(c);
      return 0;
   }
   c->n_pool += count;
   return at;
}

/* The class of a type's scalar @k and where it is, in bytes, in a buffer
 * (@bytes NULL: not asked; the type then needs no layout). */
static unsigned scalar_at(spvg_ctx *c, uint32_t type, unsigned k, uint32_t *bytes)
{
   uint32_t at = 0;
   for (;;)
   {
      const spvg_id *t = type_of(c, type);
      unsigned i;
      if (!SPVG_OK(c))
         return SPVG_C_UINT;
      switch (t->tkind)
      {
         case SPVG_T_BOOL: case SPVG_T_INT: case SPVG_T_FLOAT:
            if (bytes)
               *bytes = at;
            return t->scalar;
         case SPVG_T_VECTOR:
            if (bytes)
               *bytes = at + 4 * k;
            return t->scalar;
         case SPVG_T_ARRAY:
         {
            const unsigned each = type_of(c, t->a)->scalars;
            if (!each)
            {
               SPVG_REFUSE(c);
               return SPVG_C_UINT;
            }
            at += (k / each) * t->b;
            k %= each;
            type = t->a;
            break;
         }
         case SPVG_T_STRUCT:
            for (i = 0; i < t->n; i++)
            {
               const unsigned each = type_of(c, c->members[t->b + i].type)->scalars;
               if (k < each)
                  break;
               k -= each;
            }
            if (i == t->n)
            {
               SPVG_REFUSE(c);
               return SPVG_C_UINT;
            }
            at += c->members[t->b + i].offset;
            type = c->members[t->b + i].type;
            break;
         default:
            SPVG_REFUSE(c);
            return SPVG_C_UINT;
      }
   }
}

/* a constant's scalar 0, for what must be one: an array's length, a
 * struct's member */
static uint32_t const_of(spvg_ctx *c, uint32_t id)
{
   const spvg_id *e = id_of(c, id);
   if (e->kind != SPVG_K_CONST)
   {
      SPVG_REFUSE(c);
      return 0;
   }
   return c->pool[e->a];
}

/* a result: its scalars' places */
static uint32_t result(spvg_ctx *c, uint32_t type, uint32_t id)
{
   spvg_id *e = id_of(c, id);
   const unsigned count = type_of(c, type)->scalars;
   if (e->kind != SPVG_K_NONE)
      SPVG_REFUSE(c);
   e->kind = SPVG_K_VALUE;
   e->type = type;
   e->a = pool_take(c, count);
   return e->a;
}

/* ---- the module's head: types, constants, variables ---- */

static void define_type(spvg_ctx *c, uint32_t id, unsigned tkind, unsigned scalar, uint32_t a, uint32_t n, uint32_t scalars)
{
   spvg_id *t = id_of(c, id);
   t->kind = SPVG_K_TYPE;
   t->tkind = (uint8_t)tkind;
   t->scalar = (uint8_t)scalar;
   t->a = a;
   t->n = n;
   t->scalars = scalars;
}

static uint32_t define_const(spvg_ctx *c, uint32_t type, uint32_t id)
{
   spvg_id *e = id_of(c, id);
   e->kind = SPVG_K_CONST;
   e->type = type;
   e->a = pool_take(c, type_of(c, type)->scalars);
   return e->a;
}

static uint32_t spec_value(spvg_ctx *c, uint32_t id, uint32_t standard)
{
   unsigned i;
   if (id < SPVG_MAX_IDS && (c->deco[id].flags & 8))
      for (i = 0; i < c->n_specs; i++)
         if (c->specs[i].id == c->deco[id].spec)
            return c->specs[i].value;
   return standard;
}

/* OpSpecConstantOp, folded: the operations parallel-RDP's shaders have */
static void fold_spec_op(spvg_ctx *c, const uint32_t *w, unsigned count)
{
   const uint32_t at = define_const(c, w[1], w[2]);
   const spvg_id *t = type_of(c, w[1]);
   const unsigned op = w[3];
   unsigned k;
   if (!SPVG_OK(c))
      return;
   if (op == 81) /* CompositeExtract */
   {
      const spvg_id *from = id_of(c, w[4]);
      uint32_t type = from->type;
      unsigned first = 0, i;
      if (from->kind != SPVG_K_CONST)
      {
         SPVG_REFUSE(c);
         return;
      }
      for (i = 5; i < count; i++)
      {
         const spvg_id *ft = type_of(c, type);
         if (ft->tkind == SPVG_T_VECTOR)
         {
            first += w[i];
            type = ft->a;
         }
         else if (ft->tkind == SPVG_T_ARRAY)
         {
            first += w[i] * type_of(c, ft->a)->scalars;
            type = ft->a;
         }
         else
         {
            SPVG_REFUSE(c);
            return;
         }
      }
      for (k = 0; k < t->scalars; k++)
         c->pool[at + k] = c->pool[from->a + first + k];
      return;
   }
   for (k = 0; k < t->scalars; k++)
   {
      uint32_t x[3];
      unsigned i;
      x[0] = x[1] = x[2] = 0;
      for (i = 4; i < count && i < 7; i++)
      {
         const spvg_id *e = id_of(c, w[i]);
         if (e->kind != SPVG_K_CONST)
         {
            SPVG_REFUSE(c);
            return;
         }
         x[i - 4] = c->pool[e->a + (type_of(c, e->type)->scalars > 1 ? k : 0)];
      }
      switch (op)
      {
         case 128: x[0] = x[0] + x[1]; break;
         case 130: x[0] = x[0] - x[1]; break;
         case 132: x[0] = x[0] * x[1]; break;
         case 135: /* SDiv */
            if (!x[1] || ((int32_t)x[0] == (int32_t)0x80000000u && (int32_t)x[1] == -1))
            {
               SPVG_REFUSE(c);
               return;
            }
            x[0] = (uint32_t)((int32_t)x[0] / (int32_t)x[1]);
            break;
         case 194: x[0] = x[1] < 32 ? x[0] >> x[1] : 0; break;
         case 195: /* an arithmetic shift, whatever the compiler's is */
            if (x[1] >= 32)
               x[1] = 31;
            x[0] = (x[0] >> x[1]) | ((x[0] & 0x80000000u) && x[1] ? ~(uint32_t)0 << (32 - x[1]) : 0);
            break;
         case 196: x[0] = x[1] < 32 ? x[0] << x[1] : 0; break;
         case 197: x[0] |= x[1]; break;
         case 198: x[0] ^= x[1]; break;
         case 199: x[0] &= x[1]; break;
         case 200: x[0] = ~x[0]; break;
         case 126: x[0] = (uint32_t)0 - x[0]; break;
         case 166: x[0] = x[0] || x[1]; break;
         case 167: x[0] = x[0] && x[1]; break;
         case 168: x[0] = !x[0]; break;
         case 169: x[0] = x[0] ? x[1] : x[2]; break;
         case 170: x[0] = x[0] == x[1]; break;
         case 171: x[0] = x[0] != x[1]; break;
         case 172: x[0] = x[0] > x[1]; break;
         case 173: x[0] = (int32_t)x[0] > (int32_t)x[1]; break;
         case 174: x[0] = x[0] >= x[1]; break;
         case 175: x[0] = (int32_t)x[0] >= (int32_t)x[1]; break;
         case 176: x[0] = x[0] < x[1]; break;
         case 177: x[0] = (int32_t)x[0] < (int32_t)x[1]; break;
         case 178: x[0] = x[0] <= x[1]; break;
         case 179: x[0] = (int32_t)x[0] <= (int32_t)x[1]; break;
         default:
            SPVG_REFUSE(c);
            return;
      }
      c->pool[at + k] = x[0];
   }
}

static void read_head(spvg_ctx *c)
{
   unsigned at = 5;
   while (at < c->n && SPVG_OK(c))
   {
      const uint32_t *w = &c->w[at];
      const unsigned op = w[0] & 0xffffu, count = w[0] >> 16;
      unsigned i;
      if (!count || at + count > c->n)
      {
         SPVG_REFUSE(c);
         return;
      }
      c->at_op = op;
      if (op == 54) /* Function */
      {
         if (c->code_begin)
         {
            SPVG_REFUSE(c); /* a second function */
            return;
         }
         c->code_begin = at + count;
      }
      else if (op == 56) /* FunctionEnd */
         c->code_end = at;
      else if (c->code_begin)
      {
         if (op == 248)
         {
            spvg_id *e = id_of(c, w[1]);
            e->kind = SPVG_K_LABEL;
            e->a = c->n_blocks++;
         }
         /* which images a sampler reads: those get one declared */
         else if (op == 61 && count >= 4 && id_of(c, w[3])->kind == SPVG_K_VAR)
            id_of(c, w[2])->b = id_of(c, w[3])->a + 1;
         else if ((op == 87 || op == 88) && count >= 5 && id_of(c, w[3])->b && id_of(c, w[3])->kind == SPVG_K_NONE)
            c->vars[id_of(c, w[3])->b - 1].sampled = 1;
      }
      else switch (op)
      {
         case 17: /* Capability: Shader, SampledBuffer */
            if (w[1] != 1 && w[1] != 46)
               SPVG_REFUSE(c);
            break;
         case 11:
            id_of(c, w[1])->kind = SPVG_K_IMPORT;
            c->glsl = w[1];
            break;
         case 15: /* EntryPoint: a vertex, pixel or compute shader */
            if (w[1] != 0 && w[1] != 4 && w[1] != 5)
               SPVG_REFUSE(c);
            c->stage = w[1];
            break;
         case 16:
            if (w[2] == 17 && count >= 6)
            {
               c->local_size[0] = w[3];
               c->local_size[1] = w[4];
               c->local_size[2] = w[5];
            }
            break;
         case 71: /* Decorate */
            if (w[1] < SPVG_MAX_IDS)
            {
               spvg_deco *d = &c->deco[w[1]];
               switch (w[2])
               {
                  case 34: d->set = (uint16_t)w[3]; d->flags |= 1; break;
                  case 33: d->binding = (uint16_t)w[3]; d->flags |= 2; break;
                  case 11:
                     d->builtin = (uint16_t)w[3];
                     d->flags |= 4;
                     if (w[3] == 25)
                        c->group_size_id = w[1];
                     break;
                  case 1: d->spec = (uint16_t)w[3]; d->flags |= 8; break;
                  case 6: d->stride = w[3]; break;
                  case 3: d->flags |= 16; break;
                  case 30: d->location = (uint8_t)w[3]; d->flags |= 64; break;
                  case 14: d->flags |= 128; break;
                  default: break;
               }
            }
            break;
         case 72: /* MemberDecorate: Offset; the position's place in gl_PerVertex */
            if (w[3] == 11 && w[4] == 0 && w[1] < SPVG_MAX_IDS)
            {
               if (w[2] != 0)
                  SPVG_REFUSE(c);
               c->deco[w[1]].flags |= 32;
            }
            if (w[3] == 35)
            {
               if (c->n_offsets >= SPVG_MAX_OFFSETS)
                  SPVG_REFUSE(c);
               else
               {
                  c->offsets[c->n_offsets].id = w[1];
                  c->offsets[c->n_offsets].member = w[2];
                  c->offsets[c->n_offsets++].offset = w[4];
               }
            }
            break;
         case 19: define_type(c, w[1], SPVG_T_VOID, 0, 0, 0, 0); break;
         case 20: define_type(c, w[1], SPVG_T_BOOL, SPVG_C_BOOL, 0, 1, 1); break;
         case 21:
            if (w[2] != 32)
               SPVG_REFUSE(c);
            define_type(c, w[1], SPVG_T_INT, w[3] ? SPVG_C_SINT : SPVG_C_UINT, 0, 1, 1);
            break;
         case 22:
            if (w[2] != 32)
               SPVG_REFUSE(c);
            define_type(c, w[1], SPVG_T_FLOAT, SPVG_C_FLOAT, 0, 1, 1);
            break;
         case 23:
            define_type(c, w[1], SPVG_T_VECTOR, type_of(c, w[2])->scalar, w[2], w[3], w[3]);
            break;
         case 25: /* Image: its sampled type, dimension, and whether it is sampled or stored to */
            if (w[4] || w[5] > 1 || w[6] || w[7] > 2) /* depth, multisampled */
               SPVG_REFUSE(c);
            define_type(c, w[1], SPVG_T_IMAGE, type_of(c, w[2])->scalar, w[2], 0, 0);
            id_of(c, w[1])->b = w[3] | w[7] << 8 | w[5] << 16;
            break;
         case 26: define_type(c, w[1], SPVG_T_SAMPLER, 0, 0, 0, 0); break;
         case 27:
            define_type(c, w[1], SPVG_T_SAMPLED_IMAGE, type_of(c, w[2])->scalar, w[2], 0, 0);
            id_of(c, w[1])->b = type_of(c, w[2])->b;
            break;
         case 28:
         {
            const uint32_t length = const_of(c, w[3]);
            define_type(c, w[1], SPVG_T_ARRAY, type_of(c, w[2])->scalar, w[2], length,
                  length * type_of(c, w[2])->scalars);
            id_of(c, w[1])->b = w[1] < SPVG_MAX_IDS ? c->deco[w[1]].stride : 0;
            break;
         }
         case 29:
            define_type(c, w[1], SPVG_T_RUNTIME_ARRAY, type_of(c, w[2])->scalar, w[2], 0, 0);
            id_of(c, w[1])->b = w[1] < SPVG_MAX_IDS ? c->deco[w[1]].stride : 0;
            break;
         case 30:
         {
            uint32_t scalars = 0;
            if (c->n_members + count - 2 > SPVG_MAX_MEMBERS)
            {
               SPVG_REFUSE(c);
               break;
            }
            for (i = 2; i < count; i++)
            {
               unsigned k;
               spvg_member *mb = &c->members[c->n_members + i - 2];
               mb->type = w[i];
               mb->offset = 0;
               for (k = 0; k < c->n_offsets; k++)
                  if (c->offsets[k].id == w[1] && c->offsets[k].member == i - 2)
                     mb->offset = c->offsets[k].offset;
               scalars += type_of(c, w[i])->scalars;
            }
            define_type(c, w[1], SPVG_T_STRUCT, 0, 0, count - 2, scalars);
            id_of(c, w[1])->b = c->n_members;
            c->n_members += count - 2;
            break;
         }
         case 32:
            define_type(c, w[1], SPVG_T_POINTER, 0, w[3], 0, 0);
            id_of(c, w[1])->sc = (uint8_t)w[2];
            break;
         case 33: define_type(c, w[1], SPVG_T_FUNCTION, 0, 0, 0, 0); break;
         case 24: /* Matrix */
            SPVG_REFUSE(c);
            break;
         case 41: case 48: c->pool[define_const(c, w[1], w[2])] = spec_value(c, w[2], 1) != 0; break;
         case 42: case 49: c->pool[define_const(c, w[1], w[2])] = spec_value(c, w[2], 0) != 0; break;
         case 43: case 50: c->pool[define_const(c, w[1], w[2])] = spec_value(c, w[2], w[3]); break;
         case 44: case 51:
         {
            uint32_t to = define_const(c, w[1], w[2]);
            for (i = 3; i < count && SPVG_OK(c); i++)
            {
               const spvg_id *e = id_of(c, w[i]);
               const unsigned each = type_of(c, e->type)->scalars;
               if (e->kind != SPVG_K_CONST)
               {
                  SPVG_REFUSE(c);
                  break;
               }
               memcpy(&c->pool[to], &c->pool[e->a], each * sizeof(uint32_t));
               to += each;
            }
            break;
         }
         case 46: case 1: /* ConstantNull; an undefined value is zero */
         {
            const uint32_t to = define_const(c, w[1], w[2]);
            memset(&c->pool[to], 0, type_of(c, w[1])->scalars * sizeof(uint32_t));
            break;
         }
         case 52: fold_spec_op(c, w, count); break;
         case 59: /* Variable */
         {
            const spvg_id *pt = type_of(c, w[1]);
            spvg_id *e = id_of(c, w[2]);
            spvg_var *v;
            if (c->n_vars >= SPVG_MAX_VARS || count > 4)
            {
               SPVG_REFUSE(c);
               break;
            }
            v = &c->vars[c->n_vars];
            memset(v, 0, sizeof(*v));
            v->id = w[2];
            v->type = pt->a;
            e->kind = SPVG_K_VAR;
            e->type = w[1];
            e->sc = (uint8_t)w[3];
            e->a = c->n_vars++;
            break;
         }
         default:
            break;
      }
      at += count;
   }
   if (!c->code_begin || !c->code_end || !c->n_blocks)
      SPVG_REFUSE(c);
}

static spvg_ptr *ptr_of(spvg_ctx *c, uint32_t id, spvg_ptr *whole)
{
   const spvg_id *e = id_of(c, id);
   if (e->kind == SPVG_K_PTR)
      return &c->ptrs[e->a];
   if (e->kind == SPVG_K_VAR)
   {
      /* the variable itself: all of it */
      memset(whole, 0, sizeof(*whole));
      whole->var = e->a;
      whole->type = c->vars[e->a].type;
      whole->rows_whole = 1;
      return whole;
   }
   SPVG_REFUSE(c);
   memset(whole, 0, sizeof(*whole));
   return whole;
}

static unsigned block_of(spvg_ctx *c, uint32_t label)
{
   const spvg_id *e = id_of(c, label);
   if (e->kind != SPVG_K_LABEL)
   {
      SPVG_REFUSE(c);
      return 0;
   }
   return e->a;
}

#endif
