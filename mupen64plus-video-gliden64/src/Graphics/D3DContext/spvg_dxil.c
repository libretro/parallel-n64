/* SPIR-V of one function in SSA form to DXIL (spvg_dxil.h). C89.
 *
 * DXIL has scalars only, so a SPIR-V value is its scalars, flattened in
 * order: a vector's components, a struct's members one after the other.
 * They live in one pool; an id names its first. A constant's are its bits
 * (specialization constants are folded while the module's head is read),
 * anything else's are the DXIL values made for it.
 *
 * A pointer is a variable, a place in it and the type there. The place is
 * in bytes for a buffer (the offsets and strides the module declares) and
 * in scalars for a local variable, which is an array of i32 on the stack
 * whatever its type: a float or a bool is converted as it is loaded and
 * stored. An index that is no constant adds to the place at run time. */

#include <stdlib.h>
#include <string.h>

#include "spvg_dxil.h"
#include "dxil_writer.h"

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
   dxil_ref handle;    /* a resource's handle; a local's array */
   dxil_ref sampler;   /* a sampled image's sampler, where one reads it */
   unsigned array_type;
} spvg_var;

typedef struct spvg_ptr
{
   uint32_t var, type, offset;
   dxil_ref dynamic;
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
   /* the DXIL module follows */
} spvg_ctx;

#define SPVG_MODULE(c) ((dxil_module*)(void*)((uint8_t*)(c) + sizeof(spvg_ctx)))
#define SPVG_REFUSE(c) do { if (!(c)->refused_at) { (c)->refused_at = __LINE__; (c)->refused_op = (c)->at_op; } } while (0)
#define SPVG_OK(c)     (!(c)->refused_at)

size_t spvg_scratch_size(void) { return sizeof(spvg_ctx) + dxil_module_size(); }

int spvg_refused_at(const void *scratch, unsigned *opcode)
{
   const spvg_ctx *c = (const spvg_ctx*)scratch;
   if (opcode)
      *opcode = c->refused_op;
   return c->refused_at;
}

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

static unsigned dxil_type_of(unsigned cls)
{
   return cls == SPVG_C_BOOL ? DXIL_T_I1 : cls == SPVG_C_FLOAT ? DXIL_T_FLOAT : DXIL_T_I32;
}

/* scalar @k of a value or a constant */
static dxil_ref val(spvg_ctx *c, uint32_t id, unsigned k)
{
   dxil_module *m = SPVG_MODULE(c);
   const spvg_id *e = id_of(c, id);
   if (e->kind == SPVG_K_CONST)
   {
      const unsigned cls = scalar_at(c, e->type, k, NULL);
      const uint32_t bits = c->pool[e->a + k];
      if (cls == SPVG_C_BOOL)
         return dxil_i1(m, bits != 0);
      if (cls == SPVG_C_FLOAT)
         return dxil_f32(m, bits);
      return dxil_i32(m, (int32_t)bits);
   }
   if (e->kind != SPVG_K_VALUE || k >= type_of(c, e->type)->scalars)
   {
      SPVG_REFUSE(c);
      return dxil_i32(m, 0);
   }
   return c->pool[e->a + k];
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

/* ---- resources, and the first block's top ---- */

static uint32_t type_bytes(spvg_ctx *c, uint32_t type)
{
   const spvg_id *t = type_of(c, type);
   unsigned i;
   uint32_t end = 0;
   switch (t->tkind)
   {
      case SPVG_T_BOOL: case SPVG_T_INT: case SPVG_T_FLOAT: return 4;
      case SPVG_T_VECTOR: return 4 * t->n;
      case SPVG_T_ARRAY: return t->b * t->n;
      case SPVG_T_STRUCT:
         for (i = 0; i < t->n && SPVG_OK(c); i++)
         {
            const uint32_t to = c->members[t->b + i].offset + type_bytes(c, c->members[t->b + i].type);
            if (to > end)
               end = to;
         }
         return end;
      default: break;
   }
   SPVG_REFUSE(c);
   return 0;
}

static void declare_resources(spvg_ctx *c)
{
   dxil_module *m = SPVG_MODULE(c);
   unsigned i;
   for (i = 0; i < c->n_vars && SPVG_OK(c); i++)
   {
      spvg_var *v = &c->vars[i];
      const spvg_id *e = id_of(c, v->id);
      const spvg_id *t = type_of(c, v->type);
      const spvg_deco *d = &c->deco[v->id];
      unsigned range = 0, cls = DXIL_CLASS_UAV, j;
      /* a buffer the module declares twice, as two types: one resource */
      for (j = 0; j < i; j++)
      {
         const spvg_id *other = id_of(c, c->vars[j].id);
         if (c->vars[j].what == SPVG_V_RAW_BUFFER && (e->sc == SPVG_SC_STORAGE_BUFFER || e->sc == SPVG_SC_UNIFORM)
               && (other->sc == SPVG_SC_STORAGE_BUFFER || other->sc == SPVG_SC_UNIFORM)
               && c->deco[c->vars[j].id].set == d->set && c->deco[c->vars[j].id].binding == d->binding)
            break;
      }
      if (j < i && (e->sc == SPVG_SC_STORAGE_BUFFER || (v->type < SPVG_MAX_IDS && (c->deco[v->type].flags & 16))))
      {
         v->what = SPVG_V_RAW_BUFFER;
         v->handle = c->vars[j].handle;
         continue;
      }
      switch (e->sc)
      {
         case SPVG_SC_STORAGE_BUFFER:
            v->what = SPVG_V_RAW_BUFFER;
            range = dxil_resource_add(m, DXIL_CLASS_UAV, d->set, d->binding, 11, 0, 0);
            break;
         case SPVG_SC_UNIFORM:
            if (v->type < SPVG_MAX_IDS && (c->deco[v->type].flags & 16))
            {
               v->what = SPVG_V_RAW_BUFFER;
               range = dxil_resource_add(m, DXIL_CLASS_UAV, d->set, d->binding, 11, 0, 0);
               break;
            }
            v->what = SPVG_V_CBUFFER;
            cls = DXIL_CLASS_CBV;
            range = dxil_resource_add(m, DXIL_CLASS_CBV, d->set, d->binding, 0, 0, (type_bytes(c, v->type) + 15u) & ~15u);
            break;
         case SPVG_SC_PUSH_CONSTANT:
            v->what = SPVG_V_CBUFFER;
            cls = DXIL_CLASS_CBV;
            range = dxil_resource_add(m, DXIL_CLASS_CBV, SPVG_PUSH_SPACE, 0, 0, 0, (type_bytes(c, v->type) + 15u) & ~15u);
            break;
         case SPVG_SC_UNIFORM_CONSTANT:
         {
            /* a texel buffer, a 2D image or an array of them; sampled or
             * stored to. Only an image a sampler reads has a sampler: at
             * the image's register, of its own class. */
            const unsigned dim = t->b & 0xffu, sampled = (t->b >> 8) & 0xffu, arrayed = t->b >> 16;
            if ((t->tkind != SPVG_T_IMAGE && t->tkind != SPVG_T_SAMPLED_IMAGE) || (dim != 1 && dim != 5)
                  || (sampled != 1 && sampled != 2) || (arrayed && (dim != 1 || sampled != 1))
                  || (v->sampled && (t->tkind != SPVG_T_SAMPLED_IMAGE || dim != 1 || arrayed
                        || t->scalar != SPVG_C_FLOAT)))
            {
               SPVG_REFUSE(c);
               break;
            }
            v->what = SPVG_V_IMAGE;
            v->shape = (uint8_t)(dim == 5 ? 10 : arrayed ? 7 : 2);
            v->is_float = t->scalar == SPVG_C_FLOAT;
            cls = sampled == 1 ? DXIL_CLASS_SRV : DXIL_CLASS_UAV;
            range = dxil_resource_add(m, cls, d->set, d->binding, v->shape,
                  t->scalar == SPVG_C_FLOAT ? DXIL_COMP_F32 : t->scalar == SPVG_C_SINT ? DXIL_COMP_I32 : DXIL_COMP_U32, 0);
            if (v->sampled)
            {
               dxil_ref args[5];
               args[0] = dxil_i32(m, DXIL_OP_CREATE_HANDLE);
               args[1] = dxil_i8(m, DXIL_CLASS_SAMPLER);
               args[2] = dxil_i32(m, (int32_t)dxil_resource_add(m, DXIL_CLASS_SAMPLER, d->set, d->binding, 0, 0, 0));
               args[3] = dxil_i32(m, (int32_t)d->binding);
               args[4] = dxil_i1(m, 0);
               v->sampler = dxil_call(m, DXIL_FN_CREATE_HANDLE, args, 5);
            }
            break;
         }
         case SPVG_SC_INPUT:
            if (c->stage != 5)
            {
               /* An element of the input signature. The position is row
                * 0 and location L row 1 + L in a vertex shader's outputs
                * and a pixel shader's inputs alike, so any two link. */
               v->what = SPVG_V_INPUT;
               v->is_float = t->scalar == SPVG_C_FLOAT;
               if ((d->flags & 4) && d->builtin == 42 && c->stage == 0 && t->scalars == 1) /* VertexIndex */
                  /* (the last row there is: the attributes have the first) */
                  v->element = (uint8_t)dxil_signature(m, 0, "SV_VertexID", 0, DXIL_SEM_VERTEX_ID, DXIL_COMP_U32,
                        DXIL_INTERP_NONE, 1, 31);
               else if ((d->flags & 4) && d->builtin == 15 && c->stage == 4 && t->scalars == 4) /* FragCoord */
                  v->element = (uint8_t)dxil_signature(m, 0, "SV_Position", 0, DXIL_SEM_POSITION, DXIL_COMP_F32,
                        DXIL_INTERP_NOPERSPECTIVE, 4, 0);
               else if ((d->flags & 64) && t->scalar == SPVG_C_FLOAT && t->scalars <= 4
                     && (t->tkind == SPVG_T_FLOAT || t->tkind == SPVG_T_VECTOR))
                  /* (a vertex attribute at location L: TEXCOORD L, row L) */
                  v->element = (uint8_t)dxil_signature(m, 0, "TEXCOORD", d->location, DXIL_SEM_ARBITRARY, DXIL_COMP_F32,
                        c->stage == 0 ? DXIL_INTERP_NONE : (d->flags & 128) ? DXIL_INTERP_CONSTANT : DXIL_INTERP_LINEAR,
                        t->scalars, (c->stage == 0 ? 0 : 1) + (int)d->location);
               else
                  SPVG_REFUSE(c);
               continue;
            }
            if (!(d->flags & 4))
               SPVG_REFUSE(c);
            v->what = SPVG_V_BUILTIN;
            v->builtin = d->builtin;
            continue;
         case SPVG_SC_OUTPUT:
            /* a local, as it is read as well as written; its scalars go
             * to the output signature where the function returns */
            if (c->stage == 5)
            {
               SPVG_REFUSE(c);
               continue;
            }
            v->what = SPVG_V_LOCAL;
            v->array_type = dxil_array_type(m, DXIL_T_I32, t->scalars);
            v->handle = dxil_alloca(m, v->array_type);
            v->is_float = t->scalar == SPVG_C_FLOAT;
            if (c->stage == 0 && t->tkind == SPVG_T_STRUCT && v->type < SPVG_MAX_IDS && (c->deco[v->type].flags & 32)
                  && t->scalars >= 4)
            {
               v->output = SPVG_OUT_POSITION;
               v->element = (uint8_t)dxil_signature(m, 1, "SV_Position", 0, DXIL_SEM_POSITION, DXIL_COMP_F32,
                     DXIL_INTERP_NOPERSPECTIVE, 4, 0);
            }
            else if ((d->flags & 64) && t->scalars <= 4 && (t->tkind == SPVG_T_VECTOR || t->scalars == 1)
                  && t->tkind != SPVG_T_STRUCT && t->tkind != SPVG_T_ARRAY && (c->stage == 4 || v->is_float))
            {
               v->output = SPVG_OUT_ELEMENT;
               if (c->stage == 4)
                  v->element = (uint8_t)dxil_signature(m, 1, "SV_Target", d->location, DXIL_SEM_TARGET,
                        v->is_float ? DXIL_COMP_F32 : t->scalar == SPVG_C_SINT ? DXIL_COMP_I32 : DXIL_COMP_U32,
                        DXIL_INTERP_NONE, t->scalars, (int)d->location);
               else
                  v->element = (uint8_t)dxil_signature(m, 1, "TEXCOORD", d->location, DXIL_SEM_ARBITRARY, DXIL_COMP_F32,
                        (d->flags & 128) ? DXIL_INTERP_CONSTANT : DXIL_INTERP_LINEAR, t->scalars, 1 + (int)d->location);
            }
            else
               SPVG_REFUSE(c);
            continue;
         case SPVG_SC_WORKGROUP:
            /* memory the thread group shares: a word of it */
            if ((t->tkind != SPVG_T_INT && t->tkind != SPVG_T_BOOL) || t->scalars != 1)
               SPVG_REFUSE(c);
            v->what = SPVG_V_SHARED;
            v->handle = dxil_shared_i32(m);
            continue;
         default:
            SPVG_REFUSE(c);
            continue;
      }
      if (SPVG_OK(c))
      {
         dxil_ref args[5];
         args[0] = dxil_i32(m, DXIL_OP_CREATE_HANDLE);
         args[1] = dxil_i8(m, (int)cls);
         args[2] = dxil_i32(m, (int32_t)range);
         args[3] = dxil_i32(m, cls == DXIL_CLASS_CBV && e->sc == SPVG_SC_PUSH_CONSTANT ? 0 : (int32_t)d->binding);
         args[4] = dxil_i1(m, 0);
         v->handle = dxil_call(m, DXIL_FN_CREATE_HANDLE, args, 5);
      }
   }
}

/* ---- memory ---- */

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

static dxil_ref place(spvg_ctx *c, const spvg_ptr *p, uint32_t more)
{
   dxil_module *m = SPVG_MODULE(c);
   const dxil_ref fixed = dxil_i32(m, (int32_t)(p->offset + more));
   if (!p->has_dynamic)
      return fixed;
   if (p->offset + more == 0)
      return p->dynamic;
   return dxil_binop(m, DXIL_ADD, p->dynamic, fixed);
}

/* an i32 of memory as a scalar of class @cls, and back */
static dxil_ref from_bits(spvg_ctx *c, dxil_ref bits, unsigned cls)
{
   dxil_module *m = SPVG_MODULE(c);
   if (cls == SPVG_C_FLOAT)
      return dxil_cast(m, DXIL_BITCAST, bits, DXIL_T_FLOAT);
   if (cls == SPVG_C_BOOL)
      return dxil_cmp(m, DXIL_ICMP_NE, bits, dxil_i32(m, 0));
   return bits;
}

static dxil_ref to_bits(spvg_ctx *c, dxil_ref v, unsigned cls)
{
   dxil_module *m = SPVG_MODULE(c);
   if (cls == SPVG_C_FLOAT)
      return dxil_cast(m, DXIL_BITCAST, v, DXIL_T_I32);
   if (cls == SPVG_C_BOOL)
      return dxil_cast(m, DXIL_ZEXT, v, DXIL_T_I32);
   return v;
}

static dxil_ref load_builtin(spvg_ctx *c, unsigned builtin, unsigned component)
{
   dxil_module *m = SPVG_MODULE(c);
   dxil_ref args[2];
   args[1] = dxil_i32(m, (int32_t)component);
   switch (builtin)
   {
      case 28:
         args[0] = dxil_i32(m, DXIL_OP_THREAD_ID);
         return dxil_call(m, DXIL_FN_THREAD_ID, args, 2);
      case 26:
         args[0] = dxil_i32(m, DXIL_OP_GROUP_ID);
         return dxil_call(m, DXIL_FN_GROUP_ID, args, 2);
      case 27:
         args[0] = dxil_i32(m, DXIL_OP_THREAD_ID_IN_GROUP);
         return dxil_call(m, DXIL_FN_THREAD_ID_IN_GROUP, args, 2);
      case 29:
         args[0] = dxil_i32(m, DXIL_OP_FLAT_THREAD_ID_IN_GROUP);
         return dxil_call(m, DXIL_FN_FLAT_THREAD_ID_IN_GROUP, args, 1);
      default: break;
   }
   SPVG_REFUSE(c);
   return dxil_i32(m, 0);
}

/* Loads the @count scalars at @p into @out. A buffer is read four words
 * at a time where they follow one another, a cbuffer a row at a time. */
static void load(spvg_ctx *c, const spvg_ptr *p, unsigned count, uint32_t out)
{
   dxil_module *m = SPVG_MODULE(c);
   const spvg_var *v = &c->vars[p->var];
   unsigned k = 0;
   while (k < count && SPVG_OK(c))
   {
      uint32_t bytes = 0, next = 0;
      unsigned cls, run = 1, i;
      dxil_ref args[4], got;
      switch (v->what)
      {
         case SPVG_V_RAW_BUFFER:
            cls = scalar_at(c, p->type, k, &bytes);
            while (run < 4 && k + run < count)
            {
               scalar_at(c, p->type, k + run, &next);
               if (next != bytes + 4 * run)
                  break;
               run++;
            }
            args[0] = dxil_i32(m, DXIL_OP_BUFFER_LOAD);
            args[1] = v->handle;
            args[2] = place(c, p, bytes);
            args[3] = dxil_undef(m, DXIL_T_I32);
            got = dxil_call(m, DXIL_FN_BUFFER_LOAD_I, args, 4);
            /* (validator version 1.0 counts a raw UAV's load as one of
             * several components) */
            dxil_uses_uav_load(m);
            for (i = 0; i < run; i++)
               c->pool[out + k + i] = from_bits(c, dxil_extract(m, got, i), scalar_at(c, p->type, k + i, NULL));
            (void)cls;
            break;
         case SPVG_V_CBUFFER:
            scalar_at(c, p->type, k, &bytes);
            if (p->has_dynamic && !p->rows_whole)
            {
               /* which of the row's four is known only at run time: all
                * four read, one picked */
               const dxil_ref where = place(c, p, bytes);
               const dxil_ref which = dxil_binop(m, DXIL_AND, dxil_binop(m, DXIL_LSHR, where, dxil_i32(m, 2)), dxil_i32(m, 3));
               dxil_ref pick;
               args[0] = dxil_i32(m, DXIL_OP_CBUFFER_LOAD_LEGACY);
               args[1] = v->handle;
               args[2] = dxil_binop(m, DXIL_LSHR, where, dxil_i32(m, 4));
               got = dxil_call(m, DXIL_FN_CBUFFER_I, args, 3);
               pick = dxil_extract(m, got, 3);
               for (i = 3; i-- > 0;)
                  pick = dxil_select(m, dxil_cmp(m, DXIL_ICMP_EQ, which, dxil_i32(m, (int32_t)i)), dxil_extract(m, got, i), pick);
               c->pool[out + k] = from_bits(c, pick, scalar_at(c, p->type, k, NULL));
               break;
            }
            bytes += p->offset;
            while (k + run < count)
            {
               scalar_at(c, p->type, k + run, &next);
               next += p->offset;
               if (next != bytes + 4 * run || (next >> 4) != (bytes >> 4))
                  break;
               run++;
            }
            args[0] = dxil_i32(m, DXIL_OP_CBUFFER_LOAD_LEGACY);
            args[1] = v->handle;
            args[2] = dxil_i32(m, (int32_t)(bytes >> 4));
            if (p->has_dynamic)
               args[2] = dxil_binop(m, DXIL_ADD, dxil_binop(m, DXIL_LSHR, p->dynamic, dxil_i32(m, 4)), args[2]);
            got = dxil_call(m, DXIL_FN_CBUFFER_I, args, 3);
            for (i = 0; i < run; i++)
               c->pool[out + k + i] = from_bits(c, dxil_extract(m, got, ((bytes & 15u) >> 2) + i),
                     scalar_at(c, p->type, k + i, NULL));
            break;
         case SPVG_V_LOCAL:
            got = dxil_load(m, dxil_element(m, v->array_type, v->handle, place(c, p, k)), DXIL_T_I32);
            c->pool[out + k] = from_bits(c, got, scalar_at(c, p->type, k, NULL));
            break;
         case SPVG_V_BUILTIN:
            if (p->has_dynamic)
            {
               SPVG_REFUSE(c);
               return;
            }
            c->pool[out + k] = load_builtin(c, v->builtin, p->offset + k);
            break;
         case SPVG_V_SHARED:
            c->pool[out + k] = from_bits(c, dxil_load(m, v->handle, DXIL_T_I32), scalar_at(c, p->type, k, NULL));
            break;
         case SPVG_V_INPUT:
         {
            dxil_ref in[5];
            if (p->has_dynamic)
            {
               SPVG_REFUSE(c);
               return;
            }
            in[0] = dxil_i32(m, DXIL_OP_LOAD_INPUT);
            in[1] = dxil_i32(m, v->element);
            in[2] = dxil_i32(m, 0);
            in[3] = dxil_i8(m, (int)(p->offset + k));
            in[4] = dxil_undef(m, DXIL_T_I32);
            c->pool[out + k] = dxil_call(m, v->is_float ? DXIL_FN_LOAD_INPUT_F : DXIL_FN_LOAD_INPUT_I, in, 5);
            break;
         }
         default:
            SPVG_REFUSE(c);
            return;
      }
      k += run;
   }
}

/* Where the function returns: what the output variables hold, to the
 * output signature. */
static void store_outputs(spvg_ctx *c)
{
   dxil_module *m = SPVG_MODULE(c);
   unsigned i, k;
   for (i = 0; i < c->n_vars && SPVG_OK(c); i++)
   {
      const spvg_var *v = &c->vars[i];
      const unsigned n = v->output == SPVG_OUT_POSITION ? 4 : v->output ? type_of(c, v->type)->scalars : 0;
      for (k = 0; k < n; k++)
      {
         dxil_ref args[5];
         dxil_ref x = dxil_load(m, dxil_element(m, v->array_type, v->handle, dxil_i32(m, (int32_t)k)), DXIL_T_I32);
         if (v->is_float || v->output == SPVG_OUT_POSITION)
            x = dxil_cast(m, DXIL_BITCAST, x, DXIL_T_FLOAT);
         /* D3D's clip space has y up */
         if (v->output == SPVG_OUT_POSITION && k == 1 && !(c->flags & SPVG_KEEP_CLIP_Y))
            x = dxil_binop(m, DXIL_SUB, dxil_f32(m, 0x80000000u), x);
         args[0] = dxil_i32(m, DXIL_OP_STORE_OUTPUT);
         args[1] = dxil_i32(m, v->element);
         args[2] = dxil_i32(m, 0);
         args[3] = dxil_i8(m, (int)k);
         args[4] = x;
         dxil_call(m, v->is_float || v->output == SPVG_OUT_POSITION ? DXIL_FN_STORE_OUTPUT_F : DXIL_FN_STORE_OUTPUT_I,
               args, 5);
      }
   }
}

static void store(spvg_ctx *c, const spvg_ptr *p, uint32_t value_id)
{
   dxil_module *m = SPVG_MODULE(c);
   const spvg_var *v = &c->vars[p->var];
   const unsigned count = type_of(c, p->type)->scalars;
   unsigned k = 0;
   while (k < count && SPVG_OK(c))
   {
      uint32_t bytes = 0, next = 0;
      unsigned run = 1, i;
      dxil_ref args[9];
      switch (v->what)
      {
         case SPVG_V_RAW_BUFFER:
            scalar_at(c, p->type, k, &bytes);
            while (run < 4 && k + run < count)
            {
               scalar_at(c, p->type, k + run, &next);
               if (next != bytes + 4 * run)
                  break;
               run++;
            }
            args[0] = dxil_i32(m, DXIL_OP_BUFFER_STORE);
            args[1] = v->handle;
            args[2] = place(c, p, bytes);
            args[3] = dxil_undef(m, DXIL_T_I32);
            for (i = 0; i < 4; i++)
               args[4 + i] = i < run ? to_bits(c, val(c, value_id, k + i), scalar_at(c, p->type, k + i, NULL))
                  : dxil_undef(m, DXIL_T_I32);
            args[8] = dxil_i8(m, (1 << run) - 1);
            dxil_call(m, DXIL_FN_BUFFER_STORE_I, args, 9);
            break;
         case SPVG_V_LOCAL:
            dxil_store(m, dxil_element(m, v->array_type, v->handle, place(c, p, k)),
                  to_bits(c, val(c, value_id, k), scalar_at(c, p->type, k, NULL)));
            break;
         case SPVG_V_SHARED:
            dxil_store(m, v->handle, to_bits(c, val(c, value_id, k), scalar_at(c, p->type, k, NULL)));
            break;
         default:
            SPVG_REFUSE(c);
            return;
      }
      k += run;
   }
}

/* OpAccessChain: each index a step into the type, and into the place */
static void access_chain(spvg_ctx *c, const uint32_t *w, unsigned count)
{
   dxil_module *m = SPVG_MODULE(c);
   spvg_ptr whole, p;
   spvg_id *e = id_of(c, w[2]);
   unsigned i, in_buffer;
   p = *ptr_of(c, w[3], &whole);
   in_buffer = c->vars[p.var].what == SPVG_V_RAW_BUFFER || c->vars[p.var].what == SPVG_V_CBUFFER;
   for (i = 4; i < count && SPVG_OK(c); i++)
   {
      const spvg_id *t = type_of(c, p.type);
      const spvg_id *index = id_of(c, w[i]);
      uint32_t unit, next;
      if (t->tkind == SPVG_T_STRUCT)
      {
         const uint32_t member = const_of(c, w[i]);
         unsigned k;
         if (member >= t->n)
         {
            SPVG_REFUSE(c);
            return;
         }
         if (in_buffer)
            p.offset += c->members[t->b + member].offset;
         else
            for (k = 0; k < member; k++)
               p.offset += type_of(c, c->members[t->b + k].type)->scalars;
         p.type = c->members[t->b + member].type;
         continue;
      }
      if (t->tkind == SPVG_T_VECTOR)
      {
         unit = in_buffer ? 4 : 1;
         next = t->a;
      }
      else if (t->tkind == SPVG_T_ARRAY || t->tkind == SPVG_T_RUNTIME_ARRAY)
      {
         unit = in_buffer ? t->b : type_of(c, t->a)->scalars;
         next = t->a;
         if (!unit)
         {
            SPVG_REFUSE(c);
            return;
         }
      }
      else
      {
         SPVG_REFUSE(c);
         return;
      }
      if (index->kind == SPVG_K_CONST)
         p.offset += c->pool[index->a] * unit;
      else
      {
         dxil_ref by = val(c, w[i], 0);
         if (unit != 1)
            by = dxil_binop(m, DXIL_MUL, by, dxil_i32(m, (int32_t)unit));
         p.dynamic = p.has_dynamic ? dxil_binop(m, DXIL_ADD, p.dynamic, by) : by;
         p.has_dynamic = 1;
         if (unit & 15u)
            p.rows_whole = 0;
      }
      p.type = next;
   }
   if (c->n_ptrs >= SPVG_MAX_PTRS || e->kind != SPVG_K_NONE)
   {
      SPVG_REFUSE(c);
      return;
   }
   e->kind = SPVG_K_PTR;
   e->type = w[1];
   e->a = c->n_ptrs;
   c->ptrs[c->n_ptrs++] = p;
}

/* ---- arithmetic ---- */

/* the high word of an unsigned product, in 16-bit halves: DXIL's
 * two-result multiply is one neither DirectXShaderCompiler writes nor
 * vkd3d-proton reads, and 64-bit integers are a device option */
static dxil_ref mul_high_unsigned(spvg_ctx *c, dxil_ref a, dxil_ref b)
{
   dxil_module *m = SPVG_MODULE(c);
   const dxil_ref mask = dxil_i32(m, 0xffff), sixteen = dxil_i32(m, 16);
   const dxil_ref al = dxil_binop(m, DXIL_AND, a, mask), ah = dxil_binop(m, DXIL_LSHR, a, sixteen);
   const dxil_ref bl = dxil_binop(m, DXIL_AND, b, mask), bh = dxil_binop(m, DXIL_LSHR, b, sixteen);
   const dxil_ref t = dxil_binop(m, DXIL_MUL, al, bl);
   const dxil_ref w1 = dxil_binop(m, DXIL_ADD, dxil_binop(m, DXIL_MUL, ah, bl), dxil_binop(m, DXIL_LSHR, t, sixteen));
   const dxil_ref w2 = dxil_binop(m, DXIL_ADD, dxil_binop(m, DXIL_MUL, al, bh), dxil_binop(m, DXIL_AND, w1, mask));
   return dxil_binop(m, DXIL_ADD, dxil_binop(m, DXIL_ADD, dxil_binop(m, DXIL_MUL, ah, bh),
            dxil_binop(m, DXIL_LSHR, w1, sixteen)), dxil_binop(m, DXIL_LSHR, w2, sixteen));
}

static dxil_ref int_binary(spvg_ctx *c, unsigned dx_op, dxil_ref a, dxil_ref b)
{
   dxil_module *m = SPVG_MODULE(c);
   dxil_ref args[3];
   args[0] = dxil_i32(m, (int32_t)dx_op);
   args[1] = a;
   args[2] = b;
   return dxil_call(m, DXIL_FN_BINARY_I, args, 3);
}

static dxil_ref float_binary(spvg_ctx *c, unsigned dx_op, dxil_ref a, dxil_ref b)
{
   dxil_module *m = SPVG_MODULE(c);
   dxil_ref args[3];
   args[0] = dxil_i32(m, (int32_t)dx_op);
   args[1] = a;
   args[2] = b;
   return dxil_call(m, DXIL_FN_BINARY_F, args, 3);
}

static dxil_ref int_bits(spvg_ctx *c, unsigned dx_op, dxil_ref a)
{
   dxil_module *m = SPVG_MODULE(c);
   dxil_ref args[2];
   args[0] = dxil_i32(m, (int32_t)dx_op);
   args[1] = a;
   return dxil_call(m, DXIL_FN_UNARY_BITS, args, 2);
}

/* how many scalars an operand has for a result of @count: its own, or
 * one that every component takes */
static dxil_ref operand(spvg_ctx *c, uint32_t id, unsigned k)
{
   const spvg_id *e = id_of(c, id);
   return val(c, id, type_of(c, e->type)->scalars > 1 ? k : 0);
}

static void ext_inst(spvg_ctx *c, const uint32_t *w, unsigned count)
{
   dxil_module *m = SPVG_MODULE(c);
   const unsigned n = type_of(c, w[1])->scalars;
   const uint32_t out = result(c, w[1], w[2]);
   unsigned k;
   if (w[3] != c->glsl || count < 6)
   {
      SPVG_REFUSE(c);
      return;
   }
   for (k = 0; k < n && SPVG_OK(c); k++)
   {
      const dxil_ref a = operand(c, w[5], k);
      dxil_ref r;
      switch (w[4])
      {
         case 4: /* FAbs */
         {
            dxil_ref args[2];
            args[0] = dxil_i32(m, DXIL_OP_FABS);
            args[1] = a;
            r = dxil_call(m, DXIL_FN_UNARY_F, args, 2);
            break;
         }
         case 50: /* Fma: not fused, as "a * b + c" is not required to be */
            r = dxil_binop(m, DXIL_ADD | DXIL_FAST, dxil_binop(m, DXIL_MUL | DXIL_FAST, a, operand(c, w[6], k)),
                  operand(c, w[7], k));
            break;
         case 5: /* SAbs */
            r = dxil_select(m, dxil_cmp(m, DXIL_ICMP_SLT, a, dxil_i32(m, 0)), dxil_binop(m, DXIL_SUB, dxil_i32(m, 0), a), a);
            break;
         case 37: r = float_binary(c, DXIL_OP_FMIN, a, operand(c, w[6], k)); break;
         case 40: r = float_binary(c, DXIL_OP_FMAX, a, operand(c, w[6], k)); break;
         case 43: /* FClamp */
            r = float_binary(c, DXIL_OP_FMIN, float_binary(c, DXIL_OP_FMAX, a, operand(c, w[6], k)), operand(c, w[7], k));
            break;
         case 38: r = int_binary(c, DXIL_OP_UMIN, a, operand(c, w[6], k)); break;
         case 39: r = int_binary(c, DXIL_OP_IMIN, a, operand(c, w[6], k)); break;
         case 41: r = int_binary(c, DXIL_OP_UMAX, a, operand(c, w[6], k)); break;
         case 42: r = int_binary(c, DXIL_OP_IMAX, a, operand(c, w[6], k)); break;
         case 44: /* UClamp */
            r = int_binary(c, DXIL_OP_UMIN, int_binary(c, DXIL_OP_UMAX, a, operand(c, w[6], k)), operand(c, w[7], k));
            break;
         case 45: /* SClamp */
            r = int_binary(c, DXIL_OP_IMIN, int_binary(c, DXIL_OP_IMAX, a, operand(c, w[6], k)), operand(c, w[7], k));
            break;
         case 73: r = int_bits(c, DXIL_OP_FIRST_BIT_LO, a); break;
         case 74: case 75:
         {
            /* DXIL counts from the top bit, GLSL from the bottom; none
             * found is -1 in both */
            const dxil_ref from_top = int_bits(c, w[4] == 74 ? DXIL_OP_FIRST_BIT_SHI : DXIL_OP_FIRST_BIT_HI, a);
            r = dxil_select(m, dxil_cmp(m, DXIL_ICMP_EQ, from_top, dxil_i32(m, -1)), dxil_i32(m, -1),
                  dxil_binop(m, DXIL_SUB, dxil_i32(m, 31), from_top));
            break;
         }
         default:
            SPVG_REFUSE(c);
            return;
      }
      c->pool[out + k] = r;
   }
}

/* ---- the function ---- */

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

static dxil_ref image_handle(spvg_ctx *c, uint32_t id, const spvg_var **var)
{
   const spvg_id *e = id_of(c, id);
   if (e->kind != SPVG_K_IMAGE)
   {
      SPVG_REFUSE(c);
      *var = &c->vars[0];
      return 0;
   }
   *var = &c->vars[e->a];
   return c->vars[e->a].handle;
}

static void instruction(spvg_ctx *c, const uint32_t *w, unsigned op, unsigned count, unsigned word)
{
   dxil_module *m = SPVG_MODULE(c);
   spvg_ptr whole;
   unsigned k, n;
   uint32_t out;

   switch (op)
   {
      case 248: case 246: case 247: /* Label, LoopMerge, SelectionMerge */
      case 8: case 317: /* Line, NoLine */
         return;
      case 59: /* a local variable: an array of i32 */
      {
         spvg_id *e = id_of(c, w[2]);
         spvg_var *v;
         if (c->n_vars >= SPVG_MAX_VARS || count > 4 || w[3] != SPVG_SC_FUNCTION)
         {
            SPVG_REFUSE(c);
            return;
         }
         v = &c->vars[c->n_vars];
         memset(v, 0, sizeof(*v));
         v->id = w[2];
         v->type = type_of(c, w[1])->a;
         v->what = SPVG_V_LOCAL;
         v->array_type = dxil_array_type(m, DXIL_T_I32, type_of(c, v->type)->scalars);
         v->handle = dxil_alloca(m, v->array_type);
         e->kind = SPVG_K_VAR;
         e->type = w[1];
         e->sc = SPVG_SC_FUNCTION;
         e->a = c->n_vars++;
         return;
      }
      case 65: case 66:
         access_chain(c, w, count);
         return;
      case 61: /* Load */
      {
         const spvg_id *from = id_of(c, w[3]);
         if (from->kind == SPVG_K_VAR && c->vars[from->a].what == SPVG_V_IMAGE)
         {
            spvg_id *e = id_of(c, w[2]);
            e->kind = SPVG_K_IMAGE;
            e->type = w[1];
            e->a = from->a;
            return;
         }
         out = result(c, w[1], w[2]);
         load(c, ptr_of(c, w[3], &whole), type_of(c, w[1])->scalars, out);
         return;
      }
      case 62:
         store(c, ptr_of(c, w[1], &whole), w[2]);
         return;
      case 100: /* Image: a sampled image's image */
      {
         const spvg_id *from = id_of(c, w[3]);
         spvg_id *e = id_of(c, w[2]);
         if (from->kind != SPVG_K_IMAGE)
         {
            SPVG_REFUSE(c);
            return;
         }
         e->kind = SPVG_K_IMAGE;
         e->type = w[1];
         e->a = from->a;
         return;
      }
      case 95: /* ImageFetch */
      {
         const spvg_var *v;
         dxil_ref args[9], got;
         const dxil_ref handle = image_handle(c, w[3], &v);
         out = result(c, w[1], w[2]);
         if (!SPVG_OK(c))
            return;
         if (v->shape == 10)
         {
            args[0] = dxil_i32(m, DXIL_OP_BUFFER_LOAD);
            args[1] = handle;
            args[2] = val(c, w[4], 0);
            args[3] = dxil_undef(m, DXIL_T_I32);
            got = dxil_call(m, DXIL_FN_BUFFER_LOAD_I, args, 4);
         }
         else
         {
            /* image operands: a level, then a constant offset */
            const unsigned mask = count >= 6 ? w[5] : 0;
            const uint32_t offset = (mask & 8) ? w[(mask & 2) ? 7 : 6] : 0;
            if ((mask & ~10u) || count < ((mask & 2) ? 7u : 6u) + ((mask & 8) ? 1u : 0u) - (mask ? 0u : 1u))
            {
               SPVG_REFUSE(c);
               return;
            }
            args[0] = dxil_i32(m, DXIL_OP_TEXTURE_LOAD);
            args[1] = handle;
            args[2] = (mask & 2) ? val(c, w[6], 0) : dxil_i32(m, 0);
            args[3] = val(c, w[4], 0);
            args[4] = val(c, w[4], 1);
            if (offset)
            {
               args[3] = dxil_binop(m, DXIL_ADD, args[3], val(c, offset, 0));
               args[4] = dxil_binop(m, DXIL_ADD, args[4], val(c, offset, 1));
            }
            args[5] = v->shape == 7 ? val(c, w[4], 2) : dxil_undef(m, DXIL_T_I32);
            args[6] = args[7] = args[8] = dxil_undef(m, DXIL_T_I32);
            got = dxil_call(m, v->is_float ? DXIL_FN_TEXTURE_LOAD_F : DXIL_FN_TEXTURE_LOAD_I, args, 9);
         }
         n = type_of(c, w[1])->scalars;
         for (k = 0; k < n; k++)
            c->pool[out + k] = dxil_extract(m, got, k);
         return;
      }
      case 88: /* ImageSampleExplicitLod: a level */
      {
         const spvg_var *v;
         dxil_ref args[11], got;
         const dxil_ref handle = image_handle(c, w[3], &v);
         out = result(c, w[1], w[2]);
         if (!SPVG_OK(c) || !v->sampled || count != 7 || w[5] != 2)
         {
            SPVG_REFUSE(c);
            return;
         }
         args[0] = dxil_i32(m, DXIL_OP_SAMPLE_LEVEL);
         args[1] = handle;
         args[2] = v->sampler;
         args[3] = val(c, w[4], 0);
         args[4] = val(c, w[4], 1);
         args[5] = args[6] = dxil_undef(m, DXIL_T_FLOAT);
         args[7] = args[8] = dxil_i32(m, 0);
         args[9] = dxil_undef(m, DXIL_T_I32);
         args[10] = val(c, w[6], 0);
         got = dxil_call(m, DXIL_FN_SAMPLE_LEVEL, args, 11);
         n = type_of(c, w[1])->scalars;
         for (k = 0; k < n; k++)
            c->pool[out + k] = dxil_extract(m, got, k);
         return;
      }
      case 99: /* ImageWrite */
      {
         const spvg_var *v;
         dxil_ref args[10];
         args[1] = image_handle(c, w[1], &v);
         if (!SPVG_OK(c) || v->shape != 2 || type_of(c, id_of(c, w[3])->type)->scalars != 4)
         {
            SPVG_REFUSE(c);
            return;
         }
         args[0] = dxil_i32(m, DXIL_OP_TEXTURE_STORE);
         args[2] = val(c, w[2], 0);
         args[3] = val(c, w[2], 1);
         args[4] = dxil_undef(m, DXIL_T_I32);
         for (k = 0; k < 4; k++)
            args[5 + k] = val(c, w[3], k);
         args[9] = dxil_i8(m, 15);
         dxil_call(m, v->is_float ? DXIL_FN_TEXTURE_STORE_F : DXIL_FN_TEXTURE_STORE_I, args, 10);
         return;
      }
      case 234: case 240: case 241: case 242: case 229: /* atomics on a buffer's word */
      {
         const spvg_ptr *p = ptr_of(c, w[3], &whole);
         dxil_ref args[7];
         out = result(c, w[1], w[2]);
         if (SPVG_OK(c) && c->vars[p->var].what == SPVG_V_SHARED)
         {
            c->pool[out] = dxil_atomic(m, op == 234 ? DXIL_RMW_ADD : op == 240 ? DXIL_RMW_AND : op == 241 ? DXIL_RMW_OR
                  : op == 242 ? DXIL_RMW_XOR : DXIL_RMW_XCHG, c->vars[p->var].handle, val(c, w[6], 0));
            return;
         }
         if (!SPVG_OK(c) || c->vars[p->var].what != SPVG_V_RAW_BUFFER)
         {
            SPVG_REFUSE(c);
            return;
         }
         args[0] = dxil_i32(m, DXIL_OP_ATOMIC_BINOP);
         args[1] = c->vars[p->var].handle;
         args[2] = dxil_i32(m, op == 234 ? DXIL_ATOMIC_ADD : op == 240 ? DXIL_ATOMIC_AND : op == 241 ? DXIL_ATOMIC_OR
               : op == 242 ? DXIL_ATOMIC_XOR : DXIL_ATOMIC_EXCHANGE);
         args[3] = place(c, p, 0);
         args[4] = args[5] = dxil_undef(m, DXIL_T_I32);
         args[6] = val(c, w[6], 0);
         c->pool[out] = dxil_call(m, DXIL_FN_ATOMIC_BINOP, args, 7);
         return;
      }
      case 224: case 225: /* ControlBarrier, MemoryBarrier */
      {
         const uint32_t semantics = const_of(c, w[op == 224 ? 3 : 2]);
         dxil_ref args[2];
         int mode = op == 224 ? DXIL_BARRIER_SYNC_GROUP : 0;
         if (semantics & 0x40u)
            mode |= DXIL_BARRIER_UAV_GLOBAL;
         if (semantics & 0x100u)
            mode |= DXIL_BARRIER_SHARED;
         if (!mode)
            return;
         args[0] = dxil_i32(m, DXIL_OP_BARRIER);
         args[1] = dxil_i32(m, mode);
         dxil_call(m, DXIL_FN_BARRIER, args, 2);
         return;
      }
      case 245: /* Phi: one for each scalar, its incoming values named once all exist */
      {
         uint32_t handles;
         n = type_of(c, w[1])->scalars;
         out = result(c, w[1], w[2]);
         handles = pool_take(c, n);
         if (!SPVG_OK(c) || c->n_phis >= SPVG_MAX_PHIS)
         {
            SPVG_REFUSE(c);
            return;
         }
         for (k = 0; k < n; k++)
            c->pool[out + k] = dxil_phi(m, dxil_type_of(scalar_at(c, w[1], k, NULL)), (count - 3) / 2, &c->pool[handles + k]);
         c->phis[c->n_phis].word = word;
         c->phis[c->n_phis++].first = handles;
         return;
      }
      case 249:
         dxil_br(m, block_of(c, w[1]));
         return;
      case 250:
         dxil_br_if(m, val(c, w[1], 0), block_of(c, w[2]), block_of(c, w[3]));
         return;
      case 251:
      {
         uint32_t at;
         dxil_switch(m, val(c, w[1], 0), block_of(c, w[2]), (count - 3) / 2, &at);
         for (k = 3; k + 1 < count; k += 2)
            dxil_switch_case(m, at, (k - 3) / 2, (int32_t)w[k], block_of(c, w[k + 1]));
         return;
      }
      case 253:
         store_outputs(c);
         dxil_ret(m);
         return;
      case 252: /* Kill */
      {
         dxil_ref args[2];
         if (c->stage != 4)
         {
            SPVG_REFUSE(c);
            return;
         }
         args[0] = dxil_i32(m, DXIL_OP_DISCARD);
         args[1] = dxil_i1(m, 1);
         dxil_call(m, DXIL_FN_DISCARD, args, 2);
         dxil_ret(m);
         return;
      }
      case 255:
         dxil_unreachable(m);
         return;
      case 12:
         ext_inst(c, w, count);
         return;
      default:
         break;
   }

   /* what makes a value of its operands, scalar by scalar */
   if (count < 3)
   {
      SPVG_REFUSE(c);
      return;
   }
   n = type_of(c, w[1])->scalars;
   switch (op)
   {
      case 1: /* Undef */
         out = result(c, w[1], w[2]);
         for (k = 0; k < n; k++)
            c->pool[out + k] = dxil_undef(m, dxil_type_of(scalar_at(c, w[1], k, NULL)));
         return;
      case 80: /* CompositeConstruct */
      {
         unsigned i;
         out = result(c, w[1], w[2]);
         for (i = 3, k = 0; i < count && SPVG_OK(c); i++)
         {
            const unsigned each = type_of(c, id_of(c, w[i])->type)->scalars;
            unsigned j;
            for (j = 0; j < each && k < n; j++)
               c->pool[out + k++] = val(c, w[i], j);
         }
         if (k != n)
            SPVG_REFUSE(c);
         return;
      }
      case 81: case 82: /* CompositeExtract, CompositeInsert */
      {
         const unsigned first_index = op == 81 ? 4 : 5;
         uint32_t type = id_of(c, w[op == 81 ? 3 : 4])->type;
         unsigned first = 0, i;
         for (i = first_index; i < count && SPVG_OK(c); i++)
         {
            const spvg_id *t = type_of(c, type);
            if (t->tkind == SPVG_T_VECTOR)
            {
               first += w[i];
               type = t->a;
            }
            else if (t->tkind == SPVG_T_ARRAY)
            {
               first += w[i] * type_of(c, t->a)->scalars;
               type = t->a;
            }
            else if (t->tkind == SPVG_T_STRUCT && w[i] < t->n)
            {
               unsigned j;
               for (j = 0; j < w[i]; j++)
                  first += type_of(c, c->members[t->b + j].type)->scalars;
               type = c->members[t->b + w[i]].type;
            }
            else
               SPVG_REFUSE(c);
         }
         out = result(c, w[1], w[2]);
         if (op == 81)
            for (k = 0; k < n; k++)
               c->pool[out + k] = val(c, w[3], first + k);
         else
         {
            const unsigned part = type_of(c, type)->scalars;
            for (k = 0; k < n; k++)
               c->pool[out + k] = k >= first && k < first + part ? val(c, w[3], k - first) : val(c, w[4], k);
         }
         return;
      }
      case 79: /* VectorShuffle */
      {
         const unsigned left = type_of(c, id_of(c, w[3])->type)->scalars;
         out = result(c, w[1], w[2]);
         for (k = 0; k < n && SPVG_OK(c); k++)
         {
            const uint32_t from = w[5 + k];
            c->pool[out + k] = from == 0xffffffffu ? dxil_undef(m, dxil_type_of(type_of(c, w[1])->scalar))
               : from < left ? val(c, w[3], from) : val(c, w[4], from - left);
         }
         return;
      }
      case 149: /* IAddCarry: the sums, then the carries */
         out = result(c, w[1], w[2]);
         n /= 2;
         for (k = 0; k < n && SPVG_OK(c); k++)
         {
            const dxil_ref a = operand(c, w[3], k);
            const dxil_ref sum = dxil_binop(m, DXIL_ADD, a, operand(c, w[4], k));
            c->pool[out + k] = sum;
            c->pool[out + n + k] = dxil_cast(m, DXIL_ZEXT, dxil_cmp(m, DXIL_ICMP_ULT, sum, a), DXIL_T_I32);
         }
         return;
      case 151: case 152: /* UMulExtended, SMulExtended: the low words, then the high */
         out = result(c, w[1], w[2]);
         n /= 2;
         for (k = 0; k < n && SPVG_OK(c); k++)
         {
            const dxil_ref a = operand(c, w[3], k), b = operand(c, w[4], k);
            dxil_ref high = mul_high_unsigned(c, a, b);
            if (op == 152)
            {
               /* signed from unsigned: less b where a is negative, less a where b is */
               const dxil_ref zero = dxil_i32(m, 0);
               high = dxil_binop(m, DXIL_SUB, high, dxil_select(m, dxil_cmp(m, DXIL_ICMP_SLT, a, zero), b, zero));
               high = dxil_binop(m, DXIL_SUB, high, dxil_select(m, dxil_cmp(m, DXIL_ICMP_SLT, b, zero), a, zero));
            }
            c->pool[out + k] = dxil_binop(m, DXIL_MUL, a, b);
            c->pool[out + n + k] = high;
         }
         return;
      case 148: /* Dot */
      {
         const unsigned from = type_of(c, id_of(c, w[3])->type)->scalars;
         dxil_ref args[9];
         out = result(c, w[1], w[2]);
         if (from < 2 || from > 4)
         {
            SPVG_REFUSE(c);
            return;
         }
         args[0] = dxil_i32(m, from == 2 ? DXIL_OP_DOT2 : from == 3 ? DXIL_OP_DOT3 : DXIL_OP_DOT4);
         for (k = 0; k < from; k++)
         {
            args[1 + k] = val(c, w[3], k);
            args[1 + from + k] = val(c, w[4], k);
         }
         c->pool[out] = dxil_call(m, from == 2 ? DXIL_FN_DOT2 : from == 3 ? DXIL_FN_DOT3 : DXIL_FN_DOT4, args, 1 + 2 * from);
         return;
      }
      case 154: case 155: /* Any, All */
      {
         const unsigned from = type_of(c, id_of(c, w[3])->type)->scalars;
         dxil_ref r = val(c, w[3], 0);
         out = result(c, w[1], w[2]);
         for (k = 1; k < from && SPVG_OK(c); k++)
            r = dxil_binop(m, op == 154 ? DXIL_OR : DXIL_AND, r, val(c, w[3], k));
         c->pool[out] = r;
         return;
      }
      default:
         break;
   }

   out = result(c, w[1], w[2]);
   for (k = 0; k < n && SPVG_OK(c); k++)
   {
      const unsigned cls = scalar_at(c, w[1], k, NULL);
      const dxil_ref a = count > 3 ? operand(c, w[3], k) : 0;
      const dxil_ref b = count > 4 ? operand(c, w[4], k) : 0;
      dxil_ref r;
      switch (op)
      {
         case 124: /* Bitcast: between integers the same bits */
         {
            const unsigned from = scalar_at(c, id_of(c, w[3])->type, k, NULL);
            if ((from == SPVG_C_FLOAT) == (cls == SPVG_C_FLOAT))
               r = a;
            else
               r = dxil_cast(m, DXIL_BITCAST, a, dxil_type_of(cls));
            break;
         }
         case 110: r = dxil_cast(m, DXIL_FPTOSI, a, DXIL_T_I32); break;
         case 109: r = dxil_cast(m, DXIL_FPTOUI, a, DXIL_T_I32); break;
         case 111: r = dxil_cast(m, DXIL_SITOFP, a, DXIL_T_FLOAT); break;
         case 112: r = dxil_cast(m, DXIL_UITOFP, a, DXIL_T_FLOAT); break;
         case 126: r = dxil_binop(m, DXIL_SUB, dxil_i32(m, 0), a); break;
         case 128: r = dxil_binop(m, DXIL_ADD, a, b); break;
         case 130: r = dxil_binop(m, DXIL_SUB, a, b); break;
         case 132: r = dxil_binop(m, DXIL_MUL, a, b); break;
         case 134: r = dxil_binop(m, DXIL_UDIV, a, b); break;
         case 135: r = dxil_binop(m, DXIL_SDIV, a, b); break;
         case 137: r = dxil_binop(m, DXIL_UREM, a, b); break;
         case 138: r = dxil_binop(m, DXIL_SREM, a, b); break;
         case 129: r = dxil_binop(m, DXIL_ADD | DXIL_FAST, a, b); break;
         case 131: r = dxil_binop(m, DXIL_SUB | DXIL_FAST, a, b); break;
         case 133: case 142: r = dxil_binop(m, DXIL_MUL | DXIL_FAST, a, b); break;
         case 136: r = dxil_binop(m, DXIL_SDIV | DXIL_FAST, a, b); break; /* (fdiv, as LLVM numbers it) */
         case 127: r = dxil_binop(m, DXIL_SUB | DXIL_FAST, dxil_f32(m, 0x80000000u), a); break;
         case 180: case 181: case 182: case 183: case 184: case 185: case 186: case 187: case 188: case 189:
         case 190: case 191:
         {
            /* FOrdEqual to FUnordGreaterThanEqual, as LLVM's fcmp numbers them */
            static const uint8_t predicate[12] = { 1, 9, 6, 14, 4, 12, 2, 10, 5, 13, 3, 11 };
            r = dxil_cmp(m, predicate[op - 180], a, b);
            break;
         }
         case 166: r = dxil_binop(m, DXIL_OR, a, b); break;
         case 167: r = dxil_binop(m, DXIL_AND, a, b); break;
         case 168: r = dxil_binop(m, DXIL_XOR, a, dxil_i1(m, 1)); break;
         case 164: r = dxil_cmp(m, DXIL_ICMP_EQ, a, b); break;
         case 165: r = dxil_cmp(m, DXIL_ICMP_NE, a, b); break;
         case 169: r = dxil_select(m, a, b, operand(c, w[5], k)); break;
         case 170: r = dxil_cmp(m, DXIL_ICMP_EQ, a, b); break;
         case 171: r = dxil_cmp(m, DXIL_ICMP_NE, a, b); break;
         case 172: r = dxil_cmp(m, DXIL_ICMP_UGT, a, b); break;
         case 173: r = dxil_cmp(m, DXIL_ICMP_SGT, a, b); break;
         case 174: r = dxil_cmp(m, DXIL_ICMP_UGE, a, b); break;
         case 175: r = dxil_cmp(m, DXIL_ICMP_SGE, a, b); break;
         case 176: r = dxil_cmp(m, DXIL_ICMP_ULT, a, b); break;
         case 177: r = dxil_cmp(m, DXIL_ICMP_SLT, a, b); break;
         case 178: r = dxil_cmp(m, DXIL_ICMP_ULE, a, b); break;
         case 179: r = dxil_cmp(m, DXIL_ICMP_SLE, a, b); break;
         case 194: r = dxil_binop(m, DXIL_LSHR, a, b); break;
         case 195: r = dxil_binop(m, DXIL_ASHR, a, b); break;
         case 196: r = dxil_binop(m, DXIL_SHL, a, b); break;
         case 197: r = dxil_binop(m, DXIL_OR, a, b); break;
         case 198: r = dxil_binop(m, DXIL_XOR, a, b); break;
         case 199: r = dxil_binop(m, DXIL_AND, a, b); break;
         case 200: r = dxil_binop(m, DXIL_XOR, a, dxil_i32(m, -1)); break;
         case 202: case 203: /* BitFieldSExtract, BitFieldUExtract: width, offset, value */
         {
            const spvg_id *width = id_of(c, w[5]);
            dxil_ref args[4];
            /* (the dx.op takes a width's low five bits: all 32 is the value) */
            if (width->kind == SPVG_K_CONST && c->pool[width->a] >= 32)
            {
               r = a;
               break;
            }
            args[0] = dxil_i32(m, op == 202 ? DXIL_OP_IBFE : DXIL_OP_UBFE);
            args[1] = operand(c, w[5], k);
            args[2] = b;
            args[3] = a;
            r = dxil_call(m, DXIL_FN_TERTIARY_I, args, 4);
            break;
         }
         case 205: r = int_bits(c, DXIL_OP_COUNT_BITS, a); break;
         default:
            SPVG_REFUSE(c);
            return;
      }
      c->pool[out + k] = r;
   }
}

int spvg_dxil_from_spirv(void *scratch, const uint32_t *words, unsigned count,
      const spvg_spec *specs, unsigned n_specs, unsigned flags, dx_blob *out)
{
   spvg_ctx *c = (spvg_ctx*)scratch;
   dxil_module *m = SPVG_MODULE(c);
   unsigned at, i;

   memset(c, 0, offsetof(spvg_ctx, ids));
   c->w = words;
   c->n = count;
   c->specs = specs;
   c->n_specs = n_specs;
   c->flags = flags;
   c->stage = 5;
   if (count < 6 || words[0] != 0x07230203u || words[3] > SPVG_MAX_IDS)
   {
      SPVG_REFUSE(c);
      return -1;
   }
   c->bound = words[3];
   memset(c->ids, 0, c->bound * sizeof(c->ids[0]));
   memset(c->deco, 0, c->bound * sizeof(c->deco[0]));
   c->local_size[0] = c->local_size[1] = c->local_size[2] = 1;

   read_head(c);
   if (!SPVG_OK(c))
      return -1;
   dxil_begin(m, (int)c->stage);
   if (c->group_size_id)
   {
      const spvg_id *e = id_of(c, c->group_size_id);
      if (e->kind != SPVG_K_CONST || type_of(c, e->type)->scalars != 3)
         SPVG_REFUSE(c);
      else
         memcpy(c->local_size, &c->pool[e->a], sizeof(c->local_size));
   }
   if (c->stage == 5)
      dxil_thread_group(m, c->local_size[0], c->local_size[1], c->local_size[2]);
   declare_resources(c);

   for (at = c->code_begin; at < c->code_end && SPVG_OK(c); at += c->w[at] >> 16)
   {
      c->at_op = c->w[at] & 0xffffu;
      instruction(c, &c->w[at], c->at_op, c->w[at] >> 16, at);
   }
   /* each phi's incoming values, now that every value exists */
   for (i = 0; i < c->n_phis && SPVG_OK(c); i++)
   {
      const uint32_t *w = &c->w[c->phis[i].word];
      const unsigned n = type_of(c, w[1])->scalars, pairs = ((w[0] >> 16) - 3) / 2;
      unsigned k, j;
      c->at_op = 245;
      for (j = 0; j < pairs; j++)
         for (k = 0; k < n && SPVG_OK(c); k++)
            dxil_phi_from(m, c->pool[c->phis[i].first + k], j, val(c, w[3 + 2 * j], k), block_of(c, w[4 + 2 * j]));
   }
   if (!SPVG_OK(c))
      return -1;
   if (dxil_finish(m, out))
   {
      SPVG_REFUSE(c);
      return -1;
   }
   return 0;
}
