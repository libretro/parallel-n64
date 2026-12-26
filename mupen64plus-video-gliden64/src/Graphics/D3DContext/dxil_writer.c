/* A DXIL container written directly (dxil_writer.h). C89.
 *
 * The function's instructions are kept as a list while the shader is
 * translated, its operands naming values by kind and index: a value's
 * number in the bitcode is only known once the constants are all there,
 * as LLVM numbers functions, then constants, then the instructions'
 * results. dxil_finish then writes the bitstream in LLVM 3.7's layout,
 * every record unabbreviated, straight into the container. */

#include <stdlib.h>
#include <string.h>

#include "dxil_writer.h"

#define DXIL_MAX_WORDS     (1u << 20)   /* the instruction list */
#define DXIL_MAX_CONSTANTS 32768
#define DXIL_CONST_SLOTS   65536        /* a power of two above it */
#define DXIL_MAX_ARRAYS    32
#define DXIL_MAX_RESOURCES 64
#define DXIL_MAX_ELEMENTS  16

/* value references */
#define DXIL_REF_KIND      0xc0000000u
#define DXIL_REF_INDEX     0x3fffffffu
#define DXIL_REF_VALUE     0x00000000u
#define DXIL_REF_CONST     0x40000000u
#define DXIL_REF_FN        0x80000000u
#define DXIL_REF_GLOBAL    0xc0000000u

/* constants */
enum { DXIL_K_INT = 0, DXIL_K_FLOAT, DXIL_K_UNDEF };

/* the list's instructions */
enum
{
   DXIL_I_BINOP = 1, DXIL_I_CAST, DXIL_I_CMP, DXIL_I_SELECT, DXIL_I_EXTRACT, DXIL_I_ALLOCA,
   DXIL_I_LOAD, DXIL_I_STORE, DXIL_I_ELEMENT, DXIL_I_CALL, DXIL_I_BR, DXIL_I_BR_IF, DXIL_I_RET,
   DXIL_I_PHI, DXIL_I_SWITCH, DXIL_I_UNREACHABLE, DXIL_I_ATOMIC
};

/* an instruction's code and how many operands follow, in its first word */
#define DXIL_I_CODE(w)     ((w) & 0xffu)
#define DXIL_I_OPERANDS(w) ((w) >> 8)

typedef struct dxil_fn_desc
{
   const char *name;
   const char *sig;   /* the return type, then the parameters' */
} dxil_fn_desc;

/* v void, f float, i i32, b i1, c i8, H handle, R and S the float and
 * int results of a texture, C and D of a cbuffer, M dimensions */
static const dxil_fn_desc dxil_fns[DXIL_FN_COUNT] = {
   { "main", "v" },
   { "dx.op.createHandle", "Hiciib" },
   { "dx.op.loadInput.f32", "fiiici" },
   { "dx.op.loadInput.i32", "iiiici" },
   { "dx.op.storeOutput.f32", "viiicf" },
   { "dx.op.storeOutput.i32", "viiici" },
   { "dx.op.cbufferLoadLegacy.f32", "CiHi" },
   { "dx.op.cbufferLoadLegacy.i32", "DiHi" },
   { "dx.op.sample.f32", "RiHHffffiiif" },
   { "dx.op.sampleLevel.f32", "RiHHffffiiif" },
   { "dx.op.textureLoad.f32", "RiHiiiiiii" },
   { "dx.op.textureLoad.i32", "SiHiiiiiii" },
   { "dx.op.getDimensions", "MiHi" },
   { "dx.op.textureStore.f32", "viHiiiffffc" },
   { "dx.op.unary.f32", "fif" },
   { "dx.op.binary.f32", "fiff" },
   { "dx.op.dot2.f32", "fiffff" },
   { "dx.op.dot3.f32", "fiffffff" },
   { "dx.op.dot4.f32", "fiffffffff" },
   { "dx.op.discard", "vib" },
   { "dx.op.threadId.i32", "iii" },
   { "dx.op.groupId.i32", "iii" },
   { "dx.op.threadIdInGroup.i32", "iii" },
   { "dx.op.flattenedThreadIdInGroup.i32", "ii" },
   { "dx.op.bufferLoad.i32", "SiHii" },
   { "dx.op.bufferStore.i32", "viHiiiiiic" },
   { "dx.op.textureStore.i32", "viHiiiiiiic" },
   { "dx.op.atomicBinOp.i32", "iiHiiiii" },
   { "dx.op.atomicCompareExchange.i32", "iiHiiiii" },
   { "dx.op.barrier", "vii" },
   { "dx.op.unary.i32", "iii" },
   { "dx.op.unaryBits.i32", "iii" },
   { "dx.op.binary.i32", "iiii" },
   { "dx.op.tertiary.i32", "iiiii" }
};

typedef struct dxil_constant
{
   uint32_t type, kind, bits;
} dxil_constant;

typedef struct dxil_resource
{
   uint8_t  resource_class, shape, comp_type, space;
   uint32_t reg, bytes;
} dxil_resource;

typedef struct dxil_sig_element
{
   const char *name;
   uint32_t    index, row;
   uint8_t     semantic, comp_type, interpolation, cols, id;
} dxil_sig_element;

/* the bitstream, written into the blob */
typedef struct dxil_stream
{
   uint8_t  *at, *end;
   uint32_t  cur;       /* bits not yet written */
   unsigned  n_cur;
   unsigned  width;     /* of an abbreviation id here */
   struct { uint8_t *size; unsigned width; } blocks[4];
   unsigned  depth;
   int       overflow;
} dxil_stream;

struct dxil_module
{
   int       stage;
   int       overflow;
   uint64_t  flags;
   /* instructions */
   uint32_t  n_words;
   uint32_t  n_values;   /* results so far */
   uint32_t  n_blocks;   /* terminators so far */
   uint64_t  fn_used;    /* bit per function called */
   uint32_t  threads[3]; /* a compute shader's thread group */
   uint32_t  n_shared;   /* the i32s the group shares: the module's global variables */
   /* constants */
   uint16_t  const_slot[DXIL_CONST_SLOTS];
   unsigned  n_constants;
   /* arrays */
   struct { uint8_t element; uint32_t length; } arrays[DXIL_MAX_ARRAYS];
   unsigned  n_arrays;
   /* resources by class, signature elements by direction */
   dxil_resource resources[4][DXIL_MAX_RESOURCES];
   unsigned  n_resources[4];
   dxil_sig_element elements[2][DXIL_MAX_ELEMENTS];
   unsigned  n_elements[2];
   /* while writing */
   dxil_stream s;
   int       md_dry;     /* metadata: only its constants are taken in */
   unsigned  n_md;
   /* not zeroed: written before they are read, as far as counted */
   dxil_constant constants[DXIL_MAX_CONSTANTS];
   uint32_t  words[DXIL_MAX_WORDS];
};

size_t dxil_module_size(void) { return sizeof(dxil_module); }

void dxil_begin(dxil_module *m, int stage)
{
   /* everything but the constants and the instruction list */
   memset(m, 0, offsetof(dxil_module, constants));
   m->stage = stage;
}

/* ---- resources and signatures ---- */

static unsigned add_resource(dxil_module *m, unsigned cls, unsigned reg, unsigned shape, unsigned comp, unsigned bytes)
{
   return dxil_resource_add(m, cls, 0, reg, shape, comp, bytes);
}

unsigned dxil_resource_add(dxil_module *m, unsigned cls, unsigned space, unsigned reg,
      unsigned shape, unsigned comp, unsigned bytes)
{
   dxil_resource *r;
   if (m->n_resources[cls] >= DXIL_MAX_RESOURCES)
   {
      m->overflow = 1;
      return 0;
   }
   r = &m->resources[cls][m->n_resources[cls]];
   r->resource_class = (uint8_t)cls;
   r->shape = (uint8_t)shape;
   r->comp_type = (uint8_t)comp;
   r->space = (uint8_t)space;
   r->reg = reg;
   /* raw and structured buffers: DXIL's shader flag for a module with one */
   if (shape == 11 && cls != DXIL_CLASS_CBV && cls != DXIL_CLASS_SAMPLER)
      m->flags |= (uint64_t)1 << 4;
   r->bytes = bytes;
   return m->n_resources[cls]++;
}

/* shapes: 2 a 2D texture, 3 a multisampled one */
unsigned dxil_srv(dxil_module *m, unsigned reg, int multisampled, int is_uint)
{
   return add_resource(m, DXIL_CLASS_SRV, reg, multisampled ? 3 : 2, is_uint ? DXIL_COMP_U32 : DXIL_COMP_F32, 0);
}

unsigned dxil_uav(dxil_module *m, unsigned reg)
{
   return add_resource(m, DXIL_CLASS_UAV, reg, 2, DXIL_COMP_F32, 0);
}

unsigned dxil_cbv(dxil_module *m, unsigned reg, unsigned bytes)
{
   return add_resource(m, DXIL_CLASS_CBV, reg, 0, 0, bytes);
}

/* shape 11: a raw buffer, which has no element type; DXIL's shader flag
 * for one (EnableRawAndStructuredBuffers) */
unsigned dxil_srv_raw(dxil_module *m, unsigned reg)
{
   return add_resource(m, DXIL_CLASS_SRV, reg, 11, 0, 0);
}

unsigned dxil_uav_raw(dxil_module *m, unsigned reg)
{
   return add_resource(m, DXIL_CLASS_UAV, reg, 11, 0, 0);
}

void dxil_thread_group(dxil_module *m, unsigned x, unsigned y, unsigned z)
{
   m->threads[0] = x;
   m->threads[1] = y;
   m->threads[2] = z;
}

unsigned dxil_sampler(dxil_module *m, unsigned reg)
{
   return add_resource(m, DXIL_CLASS_SAMPLER, reg, 0, 0, 0);
}

/* DXIL's shader flag for it (TypedUAVLoadAdditionalFormats, which validator
 * version 1.0 sets for any typed UAV load) */
void dxil_uses_uav_load(dxil_module *m)
{
   m->flags |= (uint64_t)1 << 13;
}

unsigned dxil_signature(dxil_module *m, int output, const char *name, unsigned index,
      unsigned semantic, unsigned comp_type, unsigned interpolation, unsigned cols, int row)
{
   dxil_sig_element *e;
   output = output != 0;
   if (m->n_elements[output] >= DXIL_MAX_ELEMENTS)
   {
      m->overflow = 1;
      return 0;
   }
   e = &m->elements[output][m->n_elements[output]];
   e->name = name;
   e->index = index;
   e->row = (uint32_t)row;
   e->semantic = (uint8_t)semantic;
   e->comp_type = (uint8_t)comp_type;
   e->interpolation = (uint8_t)interpolation;
   e->cols = (uint8_t)cols;
   e->id = (uint8_t)m->n_elements[output];
   return m->n_elements[output]++;
}

/* ---- constants ---- */

static dxil_ref constant(dxil_module *m, unsigned type, unsigned kind, uint32_t bits)
{
   uint32_t h = (bits * 2654435761u) ^ (type * 40503u) ^ (kind << 7);
   unsigned i;
   h ^= h >> 15;
   for (i = 0; i < DXIL_CONST_SLOTS; i++)
   {
      unsigned slot = (h + i) & (DXIL_CONST_SLOTS - 1);
      unsigned at = m->const_slot[slot];
      const dxil_constant *k;
      if (!at)
      {
         if (m->n_constants >= DXIL_MAX_CONSTANTS)
            break;
         m->constants[m->n_constants].type = type;
         m->constants[m->n_constants].kind = kind;
         m->constants[m->n_constants].bits = bits;
         m->const_slot[slot] = (uint16_t)(m->n_constants + 1);
         return DXIL_REF_CONST | m->n_constants++;
      }
      k = &m->constants[at - 1];
      if (k->type == type && k->kind == kind && k->bits == bits)
         return DXIL_REF_CONST | (at - 1);
   }
   m->overflow = 1;
   return DXIL_REF_CONST;
}

dxil_ref dxil_i32(dxil_module *m, int32_t v) { return constant(m, DXIL_T_I32, DXIL_K_INT, (uint32_t)v); }
dxil_ref dxil_i8(dxil_module *m, int v)      { return constant(m, DXIL_T_I8, DXIL_K_INT, (uint32_t)(int32_t)(int8_t)v); }
dxil_ref dxil_i1(dxil_module *m, int v)      { return constant(m, DXIL_T_I1, DXIL_K_INT, v ? 0xffffffffu : 0u); }
dxil_ref dxil_f32(dxil_module *m, uint32_t bits) { return constant(m, DXIL_T_FLOAT, DXIL_K_FLOAT, bits); }
dxil_ref dxil_undef(dxil_module *m, unsigned type) { return constant(m, type, DXIL_K_UNDEF, 0); }

/* ---- types ---- */

/* after the fixed types: each function's, then each array and its pointer */
#define DXIL_T_FN(fn)    (DXIL_T_FIXED + (fn) - 1)
#define DXIL_T_ARRAY0    (DXIL_T_FIXED + DXIL_FN_COUNT - 1)

unsigned dxil_array_type(dxil_module *m, unsigned element, unsigned length)
{
   unsigned i;
   for (i = 0; i < m->n_arrays; i++)
      if (m->arrays[i].element == element && m->arrays[i].length == length)
         return DXIL_T_ARRAY0 + 2 * i;
   if (m->n_arrays >= DXIL_MAX_ARRAYS)
   {
      m->overflow = 1;
      return DXIL_T_ARRAY0;
   }
   m->arrays[m->n_arrays].element = (uint8_t)element;
   m->arrays[m->n_arrays].length = length;
   return DXIL_T_ARRAY0 + 2 * m->n_arrays++;
}

/* ---- instructions ---- */

static uint32_t *instruction(dxil_module *m, unsigned code, unsigned operands)
{
   uint32_t *w;
   if (m->n_words + 1 + operands > DXIL_MAX_WORDS)
   {
      m->overflow = 1;
      m->n_words = 0;
   }
   w = &m->words[m->n_words];
   w[0] = code | operands << 8;
   m->n_words += 1 + operands;
   return w + 1;
}

static dxil_ref value(dxil_module *m)
{
   return DXIL_REF_VALUE | m->n_values++;
}

dxil_ref dxil_binop(dxil_module *m, unsigned op, dxil_ref a, dxil_ref b)
{
   uint32_t *w = instruction(m, DXIL_I_BINOP, 3);
   w[0] = a; w[1] = b; w[2] = op;
   return value(m);
}

dxil_ref dxil_cast(dxil_module *m, unsigned op, dxil_ref a, unsigned type)
{
   uint32_t *w = instruction(m, DXIL_I_CAST, 3);
   w[0] = a; w[1] = type; w[2] = op;
   return value(m);
}

dxil_ref dxil_cmp(dxil_module *m, unsigned predicate, dxil_ref a, dxil_ref b)
{
   uint32_t *w = instruction(m, DXIL_I_CMP, 3);
   w[0] = a; w[1] = b; w[2] = predicate;
   return value(m);
}

dxil_ref dxil_select(dxil_module *m, dxil_ref cond, dxil_ref a, dxil_ref b)
{
   uint32_t *w = instruction(m, DXIL_I_SELECT, 3);
   w[0] = a; w[1] = b; w[2] = cond;
   return value(m);
}

dxil_ref dxil_extract(dxil_module *m, dxil_ref aggregate, unsigned index)
{
   uint32_t *w = instruction(m, DXIL_I_EXTRACT, 2);
   w[0] = aggregate; w[1] = index;
   return value(m);
}

dxil_ref dxil_alloca(dxil_module *m, unsigned type)
{
   uint32_t *w = instruction(m, DXIL_I_ALLOCA, 2);
   w[0] = type;
   w[1] = dxil_i32(m, 1); /* how many */
   return value(m);
}

dxil_ref dxil_load(dxil_module *m, dxil_ref pointer, unsigned type)
{
   uint32_t *w = instruction(m, DXIL_I_LOAD, 2);
   w[0] = pointer; w[1] = type;
   return value(m);
}

void dxil_store(dxil_module *m, dxil_ref pointer, dxil_ref v)
{
   uint32_t *w = instruction(m, DXIL_I_STORE, 2);
   w[0] = pointer; w[1] = v;
}

dxil_ref dxil_element(dxil_module *m, unsigned array_type, dxil_ref pointer, dxil_ref index)
{
   uint32_t *w = instruction(m, DXIL_I_ELEMENT, 4);
   w[0] = array_type; w[1] = pointer; w[2] = dxil_i32(m, 0); w[3] = index;
   return value(m);
}

dxil_ref dxil_call(dxil_module *m, unsigned fn, const dxil_ref *args, unsigned count)
{
   uint32_t *w = instruction(m, DXIL_I_CALL, 1 + count);
   w[0] = fn;
   memcpy(w + 1, args, count * sizeof(*args));
   m->fn_used |= (uint64_t)1 << fn;
   if (dxil_fns[fn].sig[0] == 'v')
      return 0;
   return value(m);
}

dxil_ref dxil_shared_i32(dxil_module *m)
{
   if (m->n_shared >= DXIL_MAX_SHARED)
   {
      m->overflow = 1;
      return DXIL_REF_GLOBAL;
   }
   /* (its initializer, among the constants) */
   dxil_i32(m, 0);
   return DXIL_REF_GLOBAL | m->n_shared++;
}

dxil_ref dxil_atomic(dxil_module *m, unsigned operation, dxil_ref pointer, dxil_ref v)
{
   uint32_t *w = instruction(m, DXIL_I_ATOMIC, 3);
   w[0] = pointer; w[1] = v; w[2] = operation;
   return value(m);
}

dxil_ref dxil_phi(dxil_module *m, unsigned type, unsigned count, uint32_t *at)
{
   uint32_t *w = instruction(m, DXIL_I_PHI, 1 + 2 * count);
   unsigned i;
   *at = (uint32_t)(w - m->words);
   w[0] = type;
   for (i = 0; i < count; i++)
   {
      w[1 + 2 * i] = dxil_undef(m, type);
      w[2 + 2 * i] = 0;
   }
   return value(m);
}

void dxil_phi_from(dxil_module *m, uint32_t at, unsigned index, dxil_ref v, unsigned block)
{
   m->words[at + 1 + 2 * index] = v;
   m->words[at + 2 + 2 * index] = block;
}

void dxil_switch(dxil_module *m, dxil_ref v, unsigned block_default, unsigned count, uint32_t *at)
{
   uint32_t *w = instruction(m, DXIL_I_SWITCH, 2 + 2 * count);
   unsigned i;
   *at = (uint32_t)(w - m->words);
   w[0] = v;
   w[1] = block_default;
   for (i = 0; i < count; i++)
   {
      w[2 + 2 * i] = dxil_i32(m, 0);
      w[3 + 2 * i] = block_default;
   }
   m->n_blocks++;
}

void dxil_switch_case(dxil_module *m, uint32_t at, unsigned index, int32_t v, unsigned block)
{
   m->words[at + 2 + 2 * index] = dxil_i32(m, v);
   m->words[at + 3 + 2 * index] = block;
}

void dxil_unreachable(dxil_module *m)
{
   instruction(m, DXIL_I_UNREACHABLE, 0);
   m->n_blocks++;
}

void dxil_br(dxil_module *m, unsigned block)
{
   uint32_t *w = instruction(m, DXIL_I_BR, 1);
   w[0] = block;
   m->n_blocks++;
}

void dxil_br_if(dxil_module *m, dxil_ref cond, unsigned block_true, unsigned block_false)
{
   uint32_t *w = instruction(m, DXIL_I_BR_IF, 3);
   w[0] = block_true; w[1] = block_false; w[2] = cond;
   m->n_blocks++;
}

void dxil_ret(dxil_module *m)
{
   instruction(m, DXIL_I_RET, 0);
   m->n_blocks++;
}

/* ---- the bitstream ---- */

static void put_bits(dxil_stream *s, uint32_t v, unsigned n)
{
   s->cur |= v << s->n_cur;
   if (s->n_cur + n < 32)
   {
      s->n_cur += n;
      return;
   }
   if (s->at + 4 > s->end)
   {
      s->overflow = 1;
      s->at = s->end - 4;
   }
   s->at[0] = (uint8_t)s->cur;
   s->at[1] = (uint8_t)(s->cur >> 8);
   s->at[2] = (uint8_t)(s->cur >> 16);
   s->at[3] = (uint8_t)(s->cur >> 24);
   s->at += 4;
   s->cur = s->n_cur ? v >> (32 - s->n_cur) : 0;
   s->n_cur = (s->n_cur + n) & 31;
}

static void put_vbr(dxil_stream *s, uint64_t v, unsigned n)
{
   const uint32_t top = 1u << (n - 1);
   while (v >= top)
   {
      put_bits(s, ((uint32_t)v & (top - 1)) | top, n);
      v >>= n - 1;
   }
   put_bits(s, (uint32_t)v, n);
}

static void align32(dxil_stream *s)
{
   if (s->n_cur)
      put_bits(s, 0, 32 - s->n_cur);
}

static void enter_block(dxil_stream *s, unsigned id, unsigned width)
{
   put_bits(s, 1, s->width); /* ENTER_SUBBLOCK */
   put_vbr(s, id, 8);
   put_vbr(s, width, 4);
   align32(s);
   s->blocks[s->depth].size = s->at;
   s->blocks[s->depth].width = s->width;
   s->depth++;
   s->width = width;
   put_bits(s, 0, 32); /* its words, at the end */
}

static void exit_block(dxil_stream *s)
{
   uint8_t *size;
   uint32_t words;
   put_bits(s, 0, s->width); /* END_BLOCK */
   align32(s);
   s->depth--;
   size = s->blocks[s->depth].size;
   words = (uint32_t)(s->at - size) / 4 - 1;
   size[0] = (uint8_t)words;
   size[1] = (uint8_t)(words >> 8);
   size[2] = (uint8_t)(words >> 16);
   size[3] = (uint8_t)(words >> 24);
   s->width = s->blocks[s->depth].width;
}

/* an unabbreviated record: its operands follow, each through put_op */
static void record(dxil_stream *s, unsigned code, unsigned operands)
{
   put_bits(s, 3, s->width); /* UNABBREV_RECORD */
   put_vbr(s, code, 6);
   put_vbr(s, operands, 6);
}

static void put_op(dxil_stream *s, uint64_t v)
{
   put_vbr(s, v, 6);
}

static void record1(dxil_stream *s, unsigned code, uint64_t a)
{
   record(s, code, 1);
   put_op(s, a);
}

static void record_string(dxil_stream *s, unsigned code, const char *text)
{
   size_t i, n = strlen(text);
   record(s, code, (unsigned)n);
   for (i = 0; i < n; i++)
      put_op(s, (uint8_t)text[i]);
}

/* ---- the module ---- */

/* bitcode's blocks and records */
enum
{
   BLOCK_MODULE = 8, BLOCK_CONSTANTS = 11, BLOCK_FUNCTION = 12, BLOCK_VALUE_SYMTAB = 14,
   BLOCK_METADATA = 15, BLOCK_TYPE = 17
};
enum
{
   MODULE_VERSION = 1, MODULE_TRIPLE = 2, MODULE_DATALAYOUT = 3, MODULE_GLOBALVAR = 7, MODULE_FUNCTION = 8,
   TYPE_NUMENTRY = 1, TYPE_VOID = 2, TYPE_FLOAT = 3, TYPE_INTEGER = 7, TYPE_POINTER = 8,
   TYPE_ARRAY = 11, TYPE_STRUCT_NAME = 19, TYPE_STRUCT_NAMED = 20, TYPE_FUNCTION = 21,
   CST_SETTYPE = 1, CST_UNDEF = 3, CST_INTEGER = 4, CST_FLOAT = 6,
   MD_STRING = 1, MD_VALUE = 2, MD_NODE = 3, MD_NAME = 4, MD_NAMED_NODE = 10,
   VST_ENTRY = 1,
   FUNC_DECLAREBLOCKS = 1, FUNC_BINOP = 2, FUNC_CAST = 3, FUNC_RET = 10, FUNC_BR = 11,
   FUNC_SWITCH = 12, FUNC_UNREACHABLE = 15, FUNC_PHI = 16, FUNC_ATOMICRMW = 38,
   FUNC_ALLOCA = 19, FUNC_LOAD = 20, FUNC_EXTRACTVAL = 26, FUNC_CMP2 = 28, FUNC_VSELECT = 29,
   FUNC_CALL = 34, FUNC_GEP = 43, FUNC_STORE = 44
};

static unsigned sig_type(char c)
{
   switch (c)
   {
      case 'f': return DXIL_T_FLOAT;
      case 'i': return DXIL_T_I32;
      case 'b': return DXIL_T_I1;
      case 'c': return DXIL_T_I8;
      case 'H': return DXIL_T_HANDLE;
      case 'R': return DXIL_T_RESRET_F;
      case 'S': return DXIL_T_RESRET_I;
      case 'C': return DXIL_T_CBRET_F;
      case 'D': return DXIL_T_CBRET_I;
      case 'M': return DXIL_T_DIMS;
      default: break;
   }
   return DXIL_T_VOID;
}

static void named_struct(dxil_stream *s, const char *name, unsigned element, unsigned count, unsigned last)
{
   unsigned i;
   record_string(s, TYPE_STRUCT_NAME, name);
   record(s, TYPE_STRUCT_NAMED, 1 + count + (last != DXIL_T_VOID));
   put_op(s, 0); /* not packed */
   for (i = 0; i < count; i++)
      put_op(s, element);
   if (last != DXIL_T_VOID)
      put_op(s, last);
}

static void write_types(dxil_module *m)
{
   dxil_stream *s = &m->s;
   unsigned fn, i;

   enter_block(s, BLOCK_TYPE, 4);
   record1(s, TYPE_NUMENTRY, DXIL_T_ARRAY0 + 2 * m->n_arrays);
   record(s, TYPE_VOID, 0);
   record(s, TYPE_FLOAT, 0);
   record1(s, TYPE_INTEGER, 32);
   record1(s, TYPE_INTEGER, 1);
   record1(s, TYPE_INTEGER, 8);
   record1(s, TYPE_INTEGER, 64);
   record(s, TYPE_POINTER, 2); put_op(s, DXIL_T_I8); put_op(s, 0);
   named_struct(s, "dx.types.Handle", DXIL_T_I8P, 1, DXIL_T_VOID);
   named_struct(s, "dx.types.ResRet.f32", DXIL_T_FLOAT, 4, DXIL_T_I32);
   named_struct(s, "dx.types.ResRet.i32", DXIL_T_I32, 5, DXIL_T_VOID);
   named_struct(s, "dx.types.CBufRet.f32", DXIL_T_FLOAT, 4, DXIL_T_VOID);
   named_struct(s, "dx.types.CBufRet.i32", DXIL_T_I32, 4, DXIL_T_VOID);
   named_struct(s, "dx.types.Dimensions", DXIL_T_I32, 4, DXIL_T_VOID);
   record(s, TYPE_POINTER, 2); put_op(s, DXIL_T_FLOAT); put_op(s, 0);
   record(s, TYPE_POINTER, 2); put_op(s, DXIL_T_I32); put_op(s, 0);
   record(s, TYPE_POINTER, 2); put_op(s, DXIL_T_HANDLE); put_op(s, 0);
   record(s, TYPE_FUNCTION, 2); put_op(s, 0); put_op(s, DXIL_T_VOID);
   record(s, TYPE_POINTER, 2); put_op(s, DXIL_T_MAIN); put_op(s, 0);
   record(s, TYPE_POINTER, 2); put_op(s, DXIL_T_I32); put_op(s, 3);
   for (fn = 1; fn < DXIL_FN_COUNT; fn++)
   {
      const char *sig = dxil_fns[fn].sig;
      unsigned n = (unsigned)strlen(sig);
      record(s, TYPE_FUNCTION, 1 + n);
      put_op(s, 0); /* not variadic */
      for (i = 0; i < n; i++)
         put_op(s, sig_type(sig[i]));
   }
   for (i = 0; i < m->n_arrays; i++)
   {
      record(s, TYPE_ARRAY, 2); put_op(s, m->arrays[i].length); put_op(s, m->arrays[i].element);
      record(s, TYPE_POINTER, 2); put_op(s, DXIL_T_ARRAY0 + 2 * i); put_op(s, 0);
   }
   exit_block(s);
}

/* The functions declared: main, then those called. Their value numbers. */
static unsigned fn_value(const dxil_module *m, unsigned fn)
{
   /* (the module's global variables are numbered before its functions) */
   unsigned i, n = m->n_shared;
   for (i = 0; i < fn; i++)
      if (i == DXIL_FN_MAIN || ((m->fn_used >> i) & 1u) != 0)
         n++;
   return n;
}

static unsigned fn_count(const dxil_module *m)
{
   return fn_value(m, DXIL_FN_COUNT);
}

static void write_functions(dxil_module *m)
{
   dxil_stream *s = &m->s;
   unsigned fn, i;
   for (i = 0; i < m->n_shared; i++)
   {
      /* an i32 in address space 3 (its type given: bit 1), not constant,
       * initialized to the constant zero, internal, aligned to 4 */
      record(s, MODULE_GLOBALVAR, 6);
      put_op(s, DXIL_T_I32);
      put_op(s, 2 | 3 << 2);
      put_op(s, 1 + fn_count(m) + (dxil_i32(m, 0) & DXIL_REF_INDEX));
      put_op(s, 3);
      put_op(s, 3);
      put_op(s, 0);
   }
   for (fn = 0; fn < DXIL_FN_COUNT; fn++)
   {
      if (fn != DXIL_FN_MAIN && !((m->fn_used >> fn) & 1u) != 0)
         continue;
      /* type, calling convention, a declaration, then linkage and the
       * rest, all default */
      record(s, MODULE_FUNCTION, 15);
      put_op(s, fn == DXIL_FN_MAIN ? DXIL_T_MAIN : DXIL_T_FN(fn));
      put_op(s, 0);
      put_op(s, fn != DXIL_FN_MAIN);
      for (i = 3; i < 15; i++)
         put_op(s, 0);
   }
}

static void write_constants(dxil_module *m)
{
   dxil_stream *s = &m->s;
   unsigned i, type = 0xffffffffu;
   if (!m->n_constants)
      return;
   enter_block(s, BLOCK_CONSTANTS, 4);
   for (i = 0; i < m->n_constants; i++)
   {
      const dxil_constant *k = &m->constants[i];
      if (k->type != type)
      {
         type = k->type;
         record1(s, CST_SETTYPE, type);
      }
      if (k->kind == DXIL_K_UNDEF)
         record(s, CST_UNDEF, 0);
      else if (k->kind == DXIL_K_FLOAT)
         record1(s, CST_FLOAT, k->bits);
      else
      {
         /* sign and magnitude, the sign lowest */
         int32_t v = (int32_t)k->bits;
         record1(s, CST_INTEGER, v >= 0 ? (uint64_t)v << 1 : ((uint64_t)(-(int64_t)v) << 1) | 1);
      }
   }
   exit_block(s);
}

/* ---- metadata: written twice, first for the constants it names ---- */

static unsigned md_string(dxil_module *m, const char *text)
{
   if (!m->md_dry)
      record_string(&m->s, MD_STRING, text);
   return m->n_md++;
}

static unsigned md_value(dxil_module *m, unsigned type, unsigned value_number)
{
   if (!m->md_dry)
   {
      record(&m->s, MD_VALUE, 2);
      put_op(&m->s, type);
      put_op(&m->s, value_number);
   }
   return m->n_md++;
}

static unsigned md_constant(dxil_module *m, unsigned type, dxil_ref ref)
{
   return md_value(m, type, fn_count(m) + (ref & DXIL_REF_INDEX));
}

static unsigned md_i32(dxil_module *m, int32_t v) { return md_constant(m, DXIL_T_I32, dxil_i32(m, v)); }
static unsigned md_i8(dxil_module *m, int v)      { return md_constant(m, DXIL_T_I8, dxil_i8(m, v)); }
static unsigned md_i1(dxil_module *m, int v)      { return md_constant(m, DXIL_T_I1, dxil_i1(m, v)); }

#define MD_NULL 0xffffffffu

/* a node of the ids given; MD_NULL for a null operand */
static unsigned md_node(dxil_module *m, const unsigned *ids, unsigned count)
{
   unsigned i;
   if (!m->md_dry)
   {
      record(&m->s, MD_NODE, count);
      for (i = 0; i < count; i++)
         put_op(&m->s, ids[i] == MD_NULL ? 0 : ids[i] + 1);
   }
   return m->n_md++;
}

static void md_named(dxil_module *m, const char *name, unsigned id)
{
   if (m->md_dry)
      return;
   record_string(&m->s, MD_NAME, name);
   record1(&m->s, MD_NAMED_NODE, id);
}

static unsigned md_resources(dxil_module *m)
{
   unsigned lists[4], cls, i, any = 0;
   for (cls = 0; cls < 4; cls++)
   {
      unsigned nodes[DXIL_MAX_RESOURCES];
      lists[cls] = MD_NULL;
      for (i = 0; i < m->n_resources[cls]; i++)
      {
         const dxil_resource *r = &m->resources[cls][i];
         unsigned f[11], n = 0;
         f[n++] = md_i32(m, (int32_t)i);
         f[n++] = md_constant(m, DXIL_T_HANDLEP, dxil_undef(m, DXIL_T_HANDLEP));
         f[n++] = md_string(m, "");
         f[n++] = md_i32(m, r->space);
         f[n++] = md_i32(m, (int32_t)r->reg);
         f[n++] = md_i32(m, 1);               /* one register */
         if (cls == DXIL_CLASS_SRV || cls == DXIL_CLASS_UAV)
         {
            unsigned tag[2];
            f[n++] = md_i32(m, r->shape);
            if (cls == DXIL_CLASS_SRV)
               f[n++] = md_i32(m, 0);         /* sample count */
            else
            {
               f[n++] = md_i1(m, 0);          /* globally coherent */
               f[n++] = md_i1(m, 0);          /* counter */
               f[n++] = md_i1(m, 0);          /* rasterizer ordered */
            }
            if (r->shape == 11)
               f[n++] = MD_NULL;              /* a raw buffer has no element type */
            else
            {
               tag[0] = md_i32(m, 0);         /* the element type */
               tag[1] = md_i32(m, r->comp_type);
               f[n++] = md_node(m, tag, 2);
            }
         }
         else
         {
            f[n++] = md_i32(m, (int32_t)r->bytes); /* a cbuffer's size; a sampler's kind, default */
            f[n++] = MD_NULL;
         }
         nodes[i] = md_node(m, f, n);
      }
      if (m->n_resources[cls])
      {
         lists[cls] = md_node(m, nodes, m->n_resources[cls]);
         any = 1;
      }
   }
   return any ? md_node(m, lists, 4) : MD_NULL;
}

static unsigned md_signature(dxil_module *m, int output)
{
   unsigned nodes[DXIL_MAX_ELEMENTS], i;
   if (!m->n_elements[output])
      return MD_NULL;
   for (i = 0; i < m->n_elements[output]; i++)
   {
      const dxil_sig_element *e = &m->elements[output][i];
      unsigned f[11], index;
      int none = e->row == 0xffffffffu;
      index = md_i32(m, (int32_t)e->index);
      f[0] = md_i32(m, e->id);
      f[1] = md_string(m, e->name);
      f[2] = md_i8(m, e->comp_type);
      f[3] = md_i8(m, e->semantic);
      f[4] = md_node(m, &index, 1);
      f[5] = md_i8(m, e->interpolation);
      f[6] = md_i32(m, 1);                    /* rows */
      f[7] = md_i8(m, e->cols);
      f[8] = md_i32(m, none ? -1 : (int32_t)e->row);
      f[9] = md_i8(m, none ? -1 : 0);         /* the first column */
      f[10] = MD_NULL;
      nodes[i] = md_node(m, f, 11);
   }
   return md_node(m, nodes, m->n_elements[output]);
}

static void write_metadata(dxil_module *m, int dry)
{
   unsigned f[5], sigs[3], version, model, resources, entry;
   m->md_dry = dry;
   m->n_md = 0;
   if (!dry)
      enter_block(&m->s, BLOCK_METADATA, 4);

   f[0] = md_i32(m, 1);
   f[1] = md_i32(m, 0);
   version = md_node(m, f, 2);

   f[0] = md_string(m, m->stage == 5 ? "cs" : m->stage == 4 ? "ps" : "vs");
   f[1] = md_i32(m, 6);
   f[2] = md_i32(m, 0);
   model = md_node(m, f, 3);

   resources = md_resources(m);

   sigs[0] = md_signature(m, 0);
   sigs[1] = md_signature(m, 1);
   sigs[2] = MD_NULL;
   f[0] = md_value(m, DXIL_T_MAINP, fn_value(m, DXIL_FN_MAIN));
   f[1] = md_string(m, "main");
   /* (a compute shader has no signatures) */
   f[2] = m->stage == 5 ? MD_NULL : md_node(m, sigs, 3);
   f[3] = resources;
   f[4] = MD_NULL;
   if (m->flags || m->stage == 5)
   {
      /* its shader flags: tag 0, 64 bits (those set fit 32); a compute
       * shader's thread group: tag 4 */
      unsigned p[4], n_p = 0;
      if (m->flags)
      {
         p[n_p++] = md_i32(m, 0);
         p[n_p++] = md_constant(m, DXIL_T_I64, constant(m, DXIL_T_I64, DXIL_K_INT, (uint32_t)m->flags));
      }
      if (m->stage == 5)
      {
         unsigned t[3];
         t[0] = md_i32(m, (int32_t)m->threads[0]);
         t[1] = md_i32(m, (int32_t)m->threads[1]);
         t[2] = md_i32(m, (int32_t)m->threads[2]);
         p[n_p++] = md_i32(m, 4);
         p[n_p++] = md_node(m, t, 3);
      }
      f[4] = md_node(m, p, n_p);
   }
   entry = md_node(m, f, 5);

   /* The named ones last, as DirectXShaderCompiler has them: readers that
    * number every record of the block (dxil-spirv, so vkd3d-proton) then
    * agree with LLVM's numbering, which leaves these out. */
   md_named(m, "dx.version", version);
   md_named(m, "dx.valver", version);
   md_named(m, "dx.shaderModel", model);
   if (resources != MD_NULL)
      md_named(m, "dx.resources", resources);
   md_named(m, "dx.entryPoints", entry);

   if (!dry)
      exit_block(&m->s);
}

static void write_symbols(dxil_module *m)
{
   dxil_stream *s = &m->s;
   unsigned fn;
   enter_block(s, BLOCK_VALUE_SYMTAB, 4);
   for (fn = 0; fn < m->n_shared; fn++)
   {
      record(s, VST_ENTRY, 3);
      put_op(s, fn);
      put_op(s, 's');
      put_op(s, (uint8_t)('0' + fn));
   }
   for (fn = 0; fn < DXIL_FN_COUNT; fn++)
   {
      const char *name = dxil_fns[fn].name;
      size_t i, n = strlen(name);
      if (fn != DXIL_FN_MAIN && !((m->fn_used >> fn) & 1u) != 0)
         continue;
      record(s, VST_ENTRY, (unsigned)(1 + n));
      put_op(s, fn_value(m, fn));
      for (i = 0; i < n; i++)
         put_op(s, (uint8_t)name[i]);
   }
   exit_block(s);
}

/* a value's number, among the functions, the constants and the results */
static uint32_t number_of(const dxil_module *m, dxil_ref ref)
{
   uint32_t index = ref & DXIL_REF_INDEX;
   switch (ref & DXIL_REF_KIND)
   {
      case DXIL_REF_FN:    return fn_value(m, index);
      case DXIL_REF_GLOBAL: return index;
      case DXIL_REF_CONST: return fn_count(m) + index;
      default: break;
   }
   return fn_count(m) + m->n_constants + index;
}

static void write_function(dxil_module *m)
{
   dxil_stream *s = &m->s;
   const uint32_t base = fn_count(m) + m->n_constants;
   uint32_t at = 0, next = base; /* the number the next result takes */

   enter_block(s, BLOCK_FUNCTION, 4);
   record1(s, FUNC_DECLAREBLOCKS, m->n_blocks);
   while (at < m->n_words)
   {
      const uint32_t *w = &m->words[at];
      unsigned code = w[0] & 0xffu, n = w[0] >> 8, i;
      at += 1 + n;
      w++;
/* operands are relative: how far back from the instruction's own number */
#define REL(ref) ((uint32_t)(next - number_of(m, (ref))))
      switch (code)
      {
         case DXIL_I_BINOP:
            record(s, FUNC_BINOP, (w[2] & DXIL_FAST) ? 4 : 3);
            put_op(s, REL(w[0])); put_op(s, REL(w[1])); put_op(s, w[2] & ~DXIL_FAST);
            if (w[2] & DXIL_FAST)
               put_op(s, 1); /* fast-math flags: unsafe algebra */
            next++;
            break;
         case DXIL_I_CAST:
            record(s, FUNC_CAST, 3);
            put_op(s, REL(w[0])); put_op(s, w[1]); put_op(s, w[2]);
            next++;
            break;
         case DXIL_I_CMP:
            record(s, FUNC_CMP2, 3);
            put_op(s, REL(w[0])); put_op(s, REL(w[1])); put_op(s, w[2]);
            next++;
            break;
         case DXIL_I_SELECT:
            record(s, FUNC_VSELECT, 3);
            put_op(s, REL(w[0])); put_op(s, REL(w[1])); put_op(s, REL(w[2]));
            next++;
            break;
         case DXIL_I_EXTRACT:
            record(s, FUNC_EXTRACTVAL, 2);
            put_op(s, REL(w[0])); put_op(s, w[1]);
            next++;
            break;
         case DXIL_I_ALLOCA:
            /* the type, the count's type and its absolute number, then
             * alignment 4 with the explicit type bit */
            record(s, FUNC_ALLOCA, 4);
            put_op(s, w[0]); put_op(s, DXIL_T_I32); put_op(s, number_of(m, w[1])); put_op(s, 3 | 1 << 6);
            next++;
            break;
         case DXIL_I_LOAD:
            record(s, FUNC_LOAD, 4);
            put_op(s, REL(w[0])); put_op(s, w[1]); put_op(s, 3); put_op(s, 0);
            next++;
            break;
         case DXIL_I_STORE:
            record(s, FUNC_STORE, 4);
            put_op(s, REL(w[0])); put_op(s, REL(w[1])); put_op(s, 3); put_op(s, 0);
            break;
         case DXIL_I_ELEMENT:
            record(s, FUNC_GEP, 5);
            put_op(s, 1); put_op(s, w[0]);
            put_op(s, REL(w[1])); put_op(s, REL(w[2])); put_op(s, REL(w[3]));
            next++;
            break;
         case DXIL_I_CALL:
            /* no attributes, the C convention with its type given */
            record(s, FUNC_CALL, 3 + n);
            put_op(s, 0); put_op(s, 1u << 15); put_op(s, DXIL_T_FN(w[0]));
            put_op(s, REL(DXIL_REF_FN | w[0]));
            for (i = 1; i < n; i++)
               put_op(s, REL(w[i]));
            if (dxil_fns[w[0]].sig[0] != 'v')
               next++;
            break;
         case DXIL_I_ATOMIC:
            /* the pointer, the value, the operation; not volatile,
             * sequentially consistent, across threads */
            record(s, FUNC_ATOMICRMW, 6);
            put_op(s, REL(w[0])); put_op(s, REL(w[1])); put_op(s, w[2]);
            put_op(s, 0); put_op(s, 6); put_op(s, 1);
            next++;
            break;
         case DXIL_I_PHI:
            /* each value relative and signed (the sign lowest): one of a
             * later instruction is a negative distance */
            record(s, FUNC_PHI, n);
            put_op(s, w[0]);
            for (i = 1; i < n; i += 2)
            {
               const int64_t d = (int64_t)next - (int64_t)number_of(m, w[i]);
               put_op(s, d >= 0 ? (uint64_t)d << 1 : ((uint64_t)-d << 1) | 1);
               put_op(s, w[i + 1]);
            }
            next++;
            break;
         case DXIL_I_SWITCH:
            /* the value's type, the value, the default; each case's
             * constant by its absolute number */
            record(s, FUNC_SWITCH, 1 + n);
            put_op(s, DXIL_T_I32); put_op(s, REL(w[0])); put_op(s, w[1]);
            for (i = 2; i < n; i += 2)
            {
               put_op(s, number_of(m, w[i]));
               put_op(s, w[i + 1]);
            }
            break;
         case DXIL_I_UNREACHABLE:
            record(s, FUNC_UNREACHABLE, 0);
            break;
         case DXIL_I_BR:
            record1(s, FUNC_BR, w[0]);
            break;
         case DXIL_I_BR_IF:
            record(s, FUNC_BR, 3);
            put_op(s, w[0]); put_op(s, w[1]); put_op(s, REL(w[2]));
            break;
         default:
            record(s, FUNC_RET, 0);
            break;
      }
#undef REL
   }
   exit_block(s);
}

/* ---- the container ---- */

static void put8(uint8_t **at, unsigned v) { *(*at)++ = (uint8_t)v; }
static void put32(uint8_t **at, uint32_t v)
{
   put8(at, v); put8(at, v >> 8); put8(at, v >> 16); put8(at, v >> 24);
}

static uint8_t *part_begin(uint8_t **at, const char *tag)
{
   uint8_t *size;
   memcpy(*at, tag, 4);
   *at += 4;
   size = *at;
   put32(at, 0);
   return size;
}

static void part_end(uint8_t **at, uint8_t *size)
{
   uint8_t *p = size;
   put32(&p, (uint32_t)(*at - size - 4));
}

/* The element before @i with its name, where validator version 1.0 has
 * the two share it: a system value's, as two render targets'. An
 * arbitrary semantic's name is written once an element. */
static int signature_name_of(const dxil_module *m, int output, unsigned i)
{
   const dxil_sig_element *e = &m->elements[output][i];
   unsigned k;
   if (e->semantic != DXIL_SEM_ARBITRARY)
      for (k = 0; k < i; k++)
         if (!strcmp(m->elements[output][k].name, e->name))
            return (int)k;
   return -1;
}

/* A signature part: the elements in register order, then the names (not
 * padded: as validator version 1.0 has them). */
static void write_signature(const dxil_module *m, uint8_t **at, int output)
{
   const dxil_sig_element *sorted[DXIL_MAX_ELEMENTS];
   uint32_t name_at[DXIL_MAX_ELEMENTS];
   unsigned n = m->n_elements[output], i, k;
   uint32_t names = 8 + 32 * n;

   for (i = 0; i < n; i++)
   {
      const dxil_sig_element *e = &m->elements[output][i];
      int shared = signature_name_of(m, output, i);
      if (shared >= 0)
         name_at[i] = name_at[shared];
      else
      {
         name_at[i] = names;
         names += (uint32_t)strlen(e->name) + 1;
      }
      for (k = i; k > 0 && sorted[k - 1]->row > e->row; k--)
         sorted[k] = sorted[k - 1];
      sorted[k] = e;
   }
   put32(at, n);
   put32(at, 8);
   for (i = 0; i < n; i++)
   {
      const dxil_sig_element *e = sorted[i];
      unsigned mask = (1u << e->cols) - 1u;
      static const uint8_t comp[10] = { 0, 0, 0, 0, 2, 1, 0, 0, 0, 3 };
      put32(at, 0); /* stream */
      put32(at, name_at[e->id]);
      put32(at, e->index);
      put32(at, e->semantic == DXIL_SEM_POSITION ? 1 : e->semantic == DXIL_SEM_CLIP_DISTANCE ? 2
            : e->semantic == DXIL_SEM_VERTEX_ID ? 6 : e->semantic == DXIL_SEM_FRONT_FACE ? 9
            : e->semantic == DXIL_SEM_TARGET ? 64 : e->semantic == DXIL_SEM_DEPTH ? 65 : 0);
      put32(at, comp[e->comp_type]);
      put32(at, e->row);
      put8(at, mask);
      put8(at, output ? ~mask & 0xffu : 0); /* never written; always read */
      put8(at, 0);
      put8(at, 0);
      put32(at, 0); /* default precision */
   }
   for (i = 0; i < n; i++)
   {
      size_t len = strlen(m->elements[output][i].name) + 1;
      if (signature_name_of(m, output, i) >= 0)
         continue;
      memcpy(*at, m->elements[output][i].name, len);
      *at += len;
   }
}

static size_t signature_bytes(const dxil_module *m, int output)
{
   size_t bytes = 8;
   unsigned i;
   for (i = 0; i < m->n_elements[output]; i++)
      bytes += 32 + (signature_name_of(m, output, i) >= 0 ? 0 : strlen(m->elements[output][i].name) + 1);
   return bytes;
}

int dxil_finish(dxil_module *m, dx_blob *out)
{
   static const char triple[] = "dxil-ms-dx";
   static const char layout[] = "e-m:e-p:32:32-i1:32-i8:32-i16:32-i32:32-i64:64-f16:32-f32:32-f64:64-n8:16:32:64";
   /* pipeline state validation's resource types, by class */
   static const uint8_t psv_type[4] = { 3, 6, 2, 1 };
   static const uint8_t psv_order[4] = { DXIL_CLASS_CBV, DXIL_CLASS_SAMPLER, DXIL_CLASS_SRV, DXIL_CLASS_UAV };
   dxil_stream *s = &m->s;
   uint8_t *at, *size, *offsets, *program;
   unsigned i, k, resources = 0;
   size_t bound;
   int depth = 0, position = 0;

   if (m->overflow)
      return -1;
   /* more UAVs than eight: DXIL's shader flag for it */
   if (m->n_resources[DXIL_CLASS_UAV] > 8)
      m->flags |= (uint64_t)1 << 15;
   /* the metadata's constants first: the function's numbers depend on
    * how many there are */
   write_metadata(m, 1);
   if (m->overflow)
      return -1;

   /* at most 6 chunks of 6 bits an operand, and the fixed tables */
   bound = 65536 + (size_t)m->n_words * 5 + (size_t)m->n_constants * 12
      + signature_bytes(m, 0) + signature_bytes(m, 1);
   if (dx_blob_reserve(out, bound))
      return -1;

   at = out->data;
   memcpy(at, "DXBC", 4);
   at += 4;
   memset(at, 0, 16);
   at += 16;
   put32(&at, 1);
   size = at;
   put32(&at, 0);
   put32(&at, 5);
   offsets = at;
   at += 5 * 4;

#define PART(n) do { uint8_t *o = offsets + 4 * (n); put32(&o, (uint32_t)(at - out->data)); } while (0)
   PART(0);
   {
      /* the features the flags ask of the device: typed UAV loads, more
       * than eight UAVs (raw buffers ask for none in shader model 6) */
      uint8_t *p = part_begin(&at, "SFI0");
      put32(&at, (m->flags & ((uint64_t)1 << 13) ? 0x800u : 0u) | (m->flags & ((uint64_t)1 << 15) ? 0x8u : 0u));
      put32(&at, 0);
      part_end(&at, p);
   }
   PART(1);
   {
      uint8_t *p = part_begin(&at, "ISG1");
      write_signature(m, &at, 0);
      part_end(&at, p);
   }
   PART(2);
   {
      uint8_t *p = part_begin(&at, "OSG1");
      write_signature(m, &at, 1);
      part_end(&at, p);
   }
   PART(3);
   {
      uint8_t *p = part_begin(&at, "PSV0");
      for (i = 0; i < m->n_elements[1]; i++)
      {
         if (m->elements[1][i].semantic == DXIL_SEM_DEPTH)
            depth = 1;
         if (m->elements[1][i].semantic == DXIL_SEM_POSITION)
            position = 1;
      }
      for (i = 0; i < 4; i++)
         resources += m->n_resources[i];
      put32(&at, 24);
      /* a pixel shader's depth output; a vertex shader's position */
      put32(&at, m->stage == 4 ? (uint32_t)depth : (uint32_t)position);
      put32(&at, 0);
      put32(&at, 0);
      put32(&at, 0);
      put32(&at, 0);          /* wave lanes: any */
      put32(&at, 0xffffffffu);
      put32(&at, resources);
      if (resources)
         put32(&at, 16);
      for (k = 0; k < 4; k++)
      {
         unsigned cls = psv_order[k];
         for (i = 0; i < m->n_resources[cls]; i++)
         {
            /* (a raw buffer's type follows its class's typed one) */
            put32(&at, psv_type[cls] + (m->resources[cls][i].shape == 11 ? 1u : 0u));
            put32(&at, m->resources[cls][i].space);
            put32(&at, m->resources[cls][i].reg);
            put32(&at, m->resources[cls][i].reg);
         }
      }
      part_end(&at, p);
   }
   PART(4);
#undef PART
   {
      uint8_t *p = part_begin(&at, "DXIL");
      uint8_t *bitcode;
      uint32_t bytes;
      program = at;
      /* the kind of shader: 0 pixel, 1 vertex, 5 compute */
      put32(&at, (m->stage == 5 ? 5u : m->stage == 4 ? 0u : 1u) << 16 | 6u << 4);
      put32(&at, 0);              /* its size in words, below */
      put32(&at, 0x4c495844u);    /* DXIL */
      put32(&at, 0x100);          /* 1.0 */
      put32(&at, 16);             /* from here to the bitcode */
      put32(&at, 0);              /* and its size, below */
      bitcode = at;

      memset(s, 0, sizeof(*s));
      s->at = at;
      s->end = out->data + out->cap;
      s->width = 2;
      put_bits(s, 0xdec04342u, 32); /* BC 0xC0DE */
      enter_block(s, BLOCK_MODULE, 3);
      record1(s, MODULE_VERSION, 1);
      write_types(m);
      record_string(s, MODULE_TRIPLE, triple);
      record_string(s, MODULE_DATALAYOUT, layout);
      write_functions(m);
      write_constants(m);
      write_metadata(m, 0);
      write_symbols(m);
      write_function(m);
      exit_block(s);
      if (s->overflow || m->overflow)
         return -1;
      at = s->at;

      bytes = (uint32_t)(at - bitcode);
      program += 4;
      put32(&program, (bytes + 24) / 4);
      program += 12;
      put32(&program, bytes);
      part_end(&at, p);
   }
   put32(&size, (uint32_t)(at - out->data));
   out->size = (size_t)(at - out->data);
   dx_container_digest(out->data, out->size);
   return 0;
}
