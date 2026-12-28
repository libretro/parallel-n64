/* A Metal library written directly (air_writer.h). C89.
 *
 * The function's instructions are kept as a list while the shader is
 * translated, its operands naming values by kind and index: a value's
 * number in the bitcode is only known once the arguments and constants are
 * all there, as LLVM numbers functions, then constants, then arguments,
 * then the instructions' results. air_finish then writes the bitstream in
 * LLVM 3.5's layout, every record unabbreviated, straight into the
 * container.
 *
 * What the metadata says, the order the container's parts are in and its
 * tags are what Apple's compiler writes for Metal 1.1. */

#include <stdlib.h>
#include <string.h>

#include "air_writer.h"

#define AIR_MAX_WORDS      (1u << 18)   /* the instruction list */
#define AIR_MAX_CONSTANTS  4096
#define AIR_CONST_SLOTS    8192         /* a power of two above it */
#define AIR_MAX_ARRAYS     16
#define AIR_MAX_ARGS       32
#define AIR_MAX_OUTS       12
#define AIR_MAX_FIELDS     16           /* of a metadata node */
#define AIR_MAX_SHARED     16

/* value references */
#define AIR_REF_KIND       0xc0000000u
#define AIR_REF_INDEX      0x3fffffffu
#define AIR_REF_VALUE      0x00000000u
#define AIR_REF_CONST      0x40000000u
#define AIR_REF_ARG        0x80000000u
#define AIR_REF_SHARED     0xc0000000u

/* constants */
enum { AIR_K_INT = 0, AIR_K_FLOAT, AIR_K_UNDEF, AIR_K_ZERO, AIR_K_SDK };

/* the list's instructions */
enum
{
   AIR_I_BINOP = 1, AIR_I_CAST, AIR_I_CMP, AIR_I_SELECT, AIR_I_EXTRACT, AIR_I_INSERT, AIR_I_ALLOCA,
   AIR_I_ELEMENT, AIR_I_LOAD, AIR_I_STORE, AIR_I_ROW, AIR_I_CALL, AIR_I_PHI, AIR_I_BR, AIR_I_BR_IF,
   AIR_I_PUT, AIR_I_RET, AIR_I_PHI_LIST, AIR_I_SWITCH, AIR_I_UNREACHABLE, AIR_I_FIRST
};
/* an instruction's code and how many operands follow, in its first word */
#define AIR_I_CODE(w)     ((w) & 0xffu)
#define AIR_I_OPERANDS(w) ((w) >> 8)

/* attribute lists, by their number in a function's or a call's record */
enum
{
   AIR_A_MAIN = 1, AIR_A_MATH, AIR_A_SAMPLE, AIR_A_READ, AIR_A_DISCARD, AIR_A_QUERY,
   AIR_A_READS, AIR_A_QUERIES,
   AIR_A_WRITE, AIR_A_ATOMIC, AIR_A_ATOMICS  /* (only where m->air_words_too) */
};

typedef struct air_fn_desc
{
   const char *air_name;
   const char *air_sig;   /* the return type, then the parameters' */
   uint8_t     air_declared, air_called; /* attribute lists */
} air_fn_desc;

/* v void, f float, i i32, b i1, U two floats, I two ints, F and J four,
 * T a texture, M a multisampled one, A an array of them, S a sampler,
 * P a word of the device's, L one a threadgroup shares */
static const air_fn_desc air_fns[AIR_FN_COUNT] = {
   { AIR_FUNCTION_NAME, "v", AIR_A_MAIN, 0 },
   { "air.floor.f32", "ff", AIR_A_MATH, AIR_A_MATH },
   { "air.fmin.f32", "fff", AIR_A_MATH, AIR_A_MATH },
   { "air.fmax.f32", "fff", AIR_A_MATH, AIR_A_MATH },
   { "air.log2.f32", "ff", AIR_A_MATH, AIR_A_MATH },
   { "air.pow.f32", "fff", AIR_A_MATH, AIR_A_MATH },
   { "air.sin.f32", "ff", AIR_A_MATH, AIR_A_MATH },
   { "air.dfdx.f32", "ff", AIR_A_READS, AIR_A_READS },
   { "air.dfdy.f32", "ff", AIR_A_READS, AIR_A_READS },
   /* where, an offset?, the offset, a level?, the level */
   { "air.sample_texture_2d.v4f32", "FTSUbIbf", AIR_A_SAMPLE, AIR_A_READS },
   { "air.read_texture_2d.v4f32", "FTIi", AIR_A_READ, AIR_A_READS },
   { "air.read_texture_2d.u.v4i32", "JTIi", AIR_A_READ, AIR_A_READS },
   { "air.read_texture_2d_ms.v4f32", "FMIi", AIR_A_READ, AIR_A_READS },
   { "air.get_width_texture_2d", "iTi", AIR_A_QUERY, AIR_A_QUERIES },
   { "air.get_height_texture_2d", "iTi", AIR_A_QUERY, AIR_A_QUERIES },
   { "air.get_width_texture_2d_ms", "iM", AIR_A_QUERY, AIR_A_QUERIES },
   { "air.get_height_texture_2d_ms", "iM", AIR_A_QUERY, AIR_A_QUERIES },
   { "air.discard_fragment", "v", AIR_A_DISCARD, AIR_A_DISCARD },
   { "air.convert.f.f32.s.i32", "fi", AIR_A_MATH, AIR_A_MATH },
   { "air.convert.f.f32.u.i32", "fi", AIR_A_MATH, AIR_A_MATH },
   { "air.convert.s.i32.f.f32", "if", AIR_A_MATH, AIR_A_MATH },
   { "air.convert.u.i32.f.f32", "if", AIR_A_MATH, AIR_A_MATH },
   { "air.fabs.f32", "ff", AIR_A_MATH, AIR_A_MATH },
   { "air.clz.i32", "iib", AIR_A_MATH, AIR_A_MATH },
   { "air.ctz.i32", "iib", AIR_A_MATH, AIR_A_MATH },
   { "air.popcount.i32", "ii", AIR_A_MATH, AIR_A_MATH },
   { "air.read_texture_2d_array.u.v4i32", "JAIii", AIR_A_READ, AIR_A_READS },
   { "air.read_texture_2d_array.v4f32", "FAIii", AIR_A_READ, AIR_A_READS },
   { "air.write_texture_2d.u.v4i32", "vTIJi", AIR_A_WRITE, AIR_A_DISCARD },
   { "air.write_texture_2d.v4f32", "vTIFi", AIR_A_WRITE, AIR_A_DISCARD },
   /* a word, the value, the order, the scope, volatile */
   { "air.atomic.global.add.u.i32", "iPiiib", AIR_A_ATOMIC, AIR_A_ATOMICS },
   { "air.atomic.global.and.u.i32", "iPiiib", AIR_A_ATOMIC, AIR_A_ATOMICS },
   { "air.atomic.global.or.u.i32", "iPiiib", AIR_A_ATOMIC, AIR_A_ATOMICS },
   { "air.atomic.global.xor.u.i32", "iPiiib", AIR_A_ATOMIC, AIR_A_ATOMICS },
   { "air.atomic.global.xchg.i32", "iPiiib", AIR_A_ATOMIC, AIR_A_ATOMICS },
   { "air.atomic.local.add.u.i32", "iLiiib", AIR_A_ATOMIC, AIR_A_ATOMICS },
   { "air.atomic.local.and.u.i32", "iLiiib", AIR_A_ATOMIC, AIR_A_ATOMICS },
   { "air.atomic.local.or.u.i32", "iLiiib", AIR_A_ATOMIC, AIR_A_ATOMICS },
   { "air.atomic.local.xor.u.i32", "iLiiib", AIR_A_ATOMIC, AIR_A_ATOMICS },
   { "air.atomic.local.xchg.i32", "iLiiib", AIR_A_ATOMIC, AIR_A_ATOMICS },
   { "air.wg.barrier", "vii", AIR_A_DISCARD, AIR_A_DISCARD }
};

typedef struct air_constant
{
   uint32_t air_type, air_kind, air_bits;
} air_constant;

/* (from AIR_ARG_BUFFER on they are pointers) */
enum
{
   AIR_ARG_ATTRIBUTE = 0, AIR_ARG_VARYING, AIR_ARG_FRAG_COORD, AIR_ARG_COLOR, AIR_ARG_VERTEX_ID, AIR_ARG_THREAD,
   AIR_ARG_BUFFER, AIR_ARG_TEXTURE, AIR_ARG_SAMPLER, AIR_ARG_WORDS
};
enum { AIR_OUT_POSITION = 0, AIR_OUT_VARYING, AIR_OUT_CLIP, AIR_OUT_COLOR, AIR_OUT_DEPTH };

typedef struct air_io
{
   uint8_t air_kind, air_type;
   uint8_t air_where;                  /* its location or index */
   uint8_t air_how;                    /* interpolation; a texture: 1 multisampled, 2 of uints, 4 an
                                        * array, 8 written; words: their access; a colour: 1 uints */
} air_io;

/* a metadata node's operand: its type and value */
typedef struct air_md
{
   uint32_t air_type, air_value;
} air_md;

/* the bitstream, written into the blob */
typedef struct air_stream
{
   uint8_t  *air_at, *air_end;
   uint32_t  air_cur;       /* bits not yet written */
   unsigned  air_n_cur;
   unsigned  air_width;     /* of an abbreviation id here */
   struct { uint8_t *air_size; unsigned air_width; } air_blocks[4];
   unsigned  air_depth;
   int       air_overflow;
} air_stream;

struct air_module
{
   int       air_stage, air_system;
   int       air_overflow;
   uint32_t  air_n_words;
   uint32_t  air_n_values;   /* results so far */
   uint32_t  air_n_blocks;   /* terminators so far */
   uint8_t   air_fn_used[AIR_FN_COUNT];   /* called */
   int       air_words_too;  /* it has types and functions after the base ones */
   unsigned  air_n_pairs;    /* texture calls that return Metal 2.3's two things */
   unsigned  air_n_plain;    /* and those that return the colour alone */
   unsigned  air_n_shared;
   uint16_t  air_const_slot[AIR_CONST_SLOTS];
   unsigned  air_n_constants;
   struct { uint8_t air_element; uint32_t air_length; } air_arrays[AIR_MAX_ARRAYS];
   unsigned  air_n_arrays;
   air_io    air_args[AIR_MAX_ARGS];
   unsigned  air_n_args;
   air_io    air_outs[AIR_MAX_OUTS];
   unsigned  air_n_outs;
   /* while writing */
   air_stream air_s;
   int       air_md_dry;     /* metadata: only its constants are taken in */
   unsigned  air_n_md;
   /* not zeroed: written before they are read, as far as counted */
   air_constant air_constants[AIR_MAX_CONSTANTS];
   uint32_t  air_words[AIR_MAX_WORDS];
};

size_t air_module_size(void) { return sizeof(air_module); }

void air_begin(air_module *m, int stage, int system)
{
   memset(m, 0, offsetof(air_module, air_constants));
   m->air_stage  = stage;
   m->air_system = system;
}

/* ---- arguments and results ---- */

static air_ref add_arg(air_module *m, unsigned kind, unsigned type, unsigned where, unsigned how)
{
   air_io *a;
   if (m->air_n_args >= AIR_MAX_ARGS)
   {
      m->air_overflow = 1;
      return AIR_REF_ARG;
   }
   a = &m->air_args[m->air_n_args];
   a->air_kind  = (uint8_t)kind;
   a->air_type  = (uint8_t)type;
   a->air_where = (uint8_t)where;
   a->air_how   = (uint8_t)how;
   return AIR_REF_ARG | m->air_n_args++;
}

air_ref air_attribute(air_module *m, unsigned type, unsigned location)
{
   return add_arg(m, AIR_ARG_ATTRIBUTE, type, location, 0);
}

air_ref air_varying(air_module *m, unsigned type, unsigned location, int interpolation)
{
   return add_arg(m, AIR_ARG_VARYING, type, location, (unsigned)interpolation);
}

air_ref air_frag_coord(air_module *m) { return add_arg(m, AIR_ARG_FRAG_COORD, AIR_T_F4, 0, 0); }
air_ref air_color(air_module *m, unsigned index) { return add_arg(m, AIR_ARG_COLOR, AIR_T_F4, index, 0); }
air_ref air_buffer(air_module *m, unsigned index) { return add_arg(m, AIR_ARG_BUFFER, AIR_T_ROW_PTR, index, 0); }

air_ref air_texture(air_module *m, unsigned index, int multisampled, int is_uint)
{
   return add_arg(m, AIR_ARG_TEXTURE, multisampled ? AIR_T_TEX_MS : AIR_T_TEX, index,
         (multisampled ? 1u : 0u) | (is_uint ? 2u : 0u));
}

air_ref air_texture_array(air_module *m, unsigned index, int is_uint)
{
   m->air_words_too = 1;
   return add_arg(m, AIR_ARG_TEXTURE, AIR_T_TEX_ARRAY, index, 4u | (is_uint ? 2u : 0u));
}

air_ref air_texture_written(air_module *m, unsigned index, int is_uint)
{
   m->air_words_too = 1;
   return add_arg(m, AIR_ARG_TEXTURE, AIR_T_TEX, index, 8u | (is_uint ? 2u : 0u));
}

air_ref air_vertex_id(air_module *m) { return add_arg(m, AIR_ARG_VERTEX_ID, AIR_T_I32, 0, 0); }

air_ref air_thread(air_module *m, int what)
{
   return add_arg(m, AIR_ARG_THREAD, what == AIR_THREAD_INDEX_IN_THREADGROUP ? AIR_T_I32 : AIR_T_I3, (unsigned)what, 0);
}

air_ref air_words(air_module *m, unsigned index, int access)
{
   m->air_words_too = 1;
   return add_arg(m, AIR_ARG_WORDS, access == AIR_WORDS_CONSTANT ? AIR_T_WORDS_CONSTANT : AIR_T_WORDS_DEVICE, index,
         (unsigned)access);
}

air_ref air_sampler(air_module *m, unsigned index) { return add_arg(m, AIR_ARG_SAMPLER, AIR_T_SAMPLER, index, 0); }

static unsigned add_out(air_module *m, unsigned kind, unsigned type, unsigned where)
{
   air_io *o;
   if (m->air_n_outs >= AIR_MAX_OUTS)
   {
      m->air_overflow = 1;
      return 0;
   }
   o = &m->air_outs[m->air_n_outs];
   o->air_kind  = (uint8_t)kind;
   o->air_type  = (uint8_t)type;
   o->air_where = (uint8_t)where;
   return m->air_n_outs++;
}

unsigned air_out_position(air_module *m) { return add_out(m, AIR_OUT_POSITION, AIR_T_F4, 0); }
unsigned air_out_varying(air_module *m, unsigned type, unsigned location) { return add_out(m, AIR_OUT_VARYING, type, location); }
unsigned air_out_clip_distance(air_module *m) { return add_out(m, AIR_OUT_CLIP, AIR_T_CLIP, 0); }
unsigned air_out_color(air_module *m, unsigned type, unsigned index) { return add_out(m, AIR_OUT_COLOR, type, index); }

unsigned air_out_color_uint(air_module *m, unsigned index)
{
   const unsigned at = add_out(m, AIR_OUT_COLOR, AIR_T_I4, index);
   m->air_outs[at].air_how = 1;
   return at;
}

unsigned air_out_depth(air_module *m) { return add_out(m, AIR_OUT_DEPTH, AIR_T_F1, 0); }

static int reads_colors(const air_module *m)
{
   unsigned i;
   for (i = 0; i < m->air_n_args; i++)
      if (m->air_args[i].air_kind == AIR_ARG_COLOR)
         return 1;
   return 0;
}

/* The version of Metal the AIR is of: 11, 20 or 23. From 2.0 on a colour has
 * a second number (of two blended together), and each call that samples,
 * reads or writes a texture one argument more, its last (texture_access).
 * From 2.3 on one that samples or reads returns two things together, the
 * colour and whether the texture has memory there, and one that samples has
 * the least level it may take before that last argument. Apple's compiler
 * says nothing of a call that is another version's: the GPU hangs. */
static int metal_version(const air_module *m)
{
   unsigned fn;
   if (!AIR_IS_IOS(m->air_system) && reads_colors(m))
      return 23;
   if (m->air_system >= AIR_MACOS_10_13)
      for (fn = AIR_FN_ATOMIC_ADD; fn <= AIR_FN_SHARED_XCHG; fn++)
         if (m->air_fn_used[fn])
            return 20;
   return 11;
}

/* What a texture's type lets be done with it, which the calls end with from
 * Metal 2.0 on: 0 sampled, 1 read, 2 written; -1: a call with no such end */
static int texture_access(unsigned fn)
{
   switch (fn)
   {
      case AIR_FN_SAMPLE: case AIR_FN_READ: case AIR_FN_READ_UINT:
      case AIR_FN_READ_ARRAY: case AIR_FN_READ_ARRAY_UINT:
         return 0;
      case AIR_FN_READ_MS:
         return 1;
      case AIR_FN_WRITE: case AIR_FN_WRITE_UINT:
         return 2;
      default:
         break;
   }
   return -1;
}

/* a function returning one colour returns it as it is, any other a
 * structure with a member for each */
static int returns_plain(const air_module *m)
{
   return m->air_n_outs == 1 && m->air_outs[0].air_kind == AIR_OUT_COLOR;
}

/* ---- constants ---- */

static air_ref constant(air_module *m, unsigned type, unsigned kind, uint32_t bits)
{
   uint32_t h = (bits * 2654435761u) ^ (type * 40503u) ^ (kind << 7);
   unsigned i;
   h ^= h >> 15;
   for (i = 0; i < AIR_CONST_SLOTS; i++)
   {
      unsigned slot = (h + i) & (AIR_CONST_SLOTS - 1);
      unsigned at = m->air_const_slot[slot];
      const air_constant *k;
      if (!at)
      {
         air_constant *made;
         if (m->air_n_constants >= AIR_MAX_CONSTANTS)
            break;
         made = &m->air_constants[m->air_n_constants];
         made->air_type = type;
         made->air_kind = kind;
         made->air_bits = bits;
         m->air_const_slot[slot] = (uint16_t)(m->air_n_constants + 1);
         return AIR_REF_CONST | m->air_n_constants++;
      }
      k = &m->air_constants[at - 1];
      if (k->air_type == type && k->air_kind == kind && k->air_bits == bits)
         return AIR_REF_CONST | (at - 1);
   }
   m->air_overflow = 1;
   return AIR_REF_CONST;
}

air_ref air_i32(air_module *m, int32_t v)       { return constant(m, AIR_T_I32, AIR_K_INT, (uint32_t)v); }
air_ref air_i1(air_module *m, int v)            { return constant(m, AIR_T_I1, AIR_K_INT, v ? 0xffffffffu : 0u); }
air_ref air_f32(air_module *m, uint32_t bits)   { return constant(m, AIR_T_F1, AIR_K_FLOAT, bits); }
air_ref air_undef(air_module *m, unsigned type) { return constant(m, type, AIR_K_UNDEF, 0); }
air_ref air_zero(air_module *m, unsigned type)  { return constant(m, type, AIR_K_ZERO, 0); }

/* ---- types ---- */

/* after the fixed types: each array and its pointer, the results'
 * structure, the words' and arrays' (where air_words_too), then each
 * function's type and its pointer */
#define AIR_T_RESULTS(m)  (AIR_T_FIXED + 2 * (m)->air_n_arrays)
#define AIR_N_WORD_TYPES  5
#define AIR_N_FNS(m)      ((m)->air_words_too ? (unsigned)AIR_FN_COUNT : (unsigned)AIR_FN_BASE_COUNT)
#define AIR_N_PAIR_TYPES  3 /* a byte; four floats and one, four ints and one */
#define AIR_T_PAIRS(m)    (AIR_T_RESULTS(m) + 1 + ((m)->air_words_too ? AIR_N_WORD_TYPES : 0))
#define AIR_T_FN(m, fn)   (AIR_T_PAIRS(m) + ((m)->air_n_pairs ? AIR_N_PAIR_TYPES : 0) + 2 * (fn))
#define AIR_T_COUNT(m)    AIR_T_FN(m, AIR_N_FNS(m))

/* a type's number in the bitcode: what those of words and arrays are is
 * only known once the arrays' are */
static unsigned type_number(const air_module *m, unsigned type)
{
   return type >= AIR_T_WORDS_DEVICE ? AIR_T_RESULTS(m) + 1 + type - AIR_T_WORDS_DEVICE : type;
}

unsigned air_array_type(air_module *m, unsigned element, unsigned length)
{
   unsigned i;
   for (i = 0; i < m->air_n_arrays; i++)
      if (m->air_arrays[i].air_element == element && m->air_arrays[i].air_length == length)
         return AIR_T_FIXED + 2 * i;
   if (m->air_n_arrays >= AIR_MAX_ARRAYS)
   {
      m->air_overflow = 1;
      return AIR_T_FIXED;
   }
   m->air_arrays[m->air_n_arrays].air_element = (uint8_t)element;
   m->air_arrays[m->air_n_arrays].air_length  = length;
   return AIR_T_FIXED + 2 * m->air_n_arrays++;
}

/* ---- instructions ---- */

static uint32_t *instruction(air_module *m, unsigned code, unsigned operands)
{
   uint32_t *w;
   if (m->air_n_words + 1 + operands > AIR_MAX_WORDS)
   {
      m->air_overflow = 1;
      m->air_n_words = 0;
   }
   w = &m->air_words[m->air_n_words];
   w[0] = code | operands << 8;
   m->air_n_words += 1 + operands;
   return w + 1;
}

static air_ref value(air_module *m) { return AIR_REF_VALUE | m->air_n_values++; }

static air_ref three(air_module *m, unsigned code, uint32_t a, uint32_t b, uint32_t c)
{
   uint32_t *w = instruction(m, code, 3);
   w[0] = a; w[1] = b; w[2] = c;
   return value(m);
}

air_ref air_binop(air_module *m, unsigned op, air_ref a, air_ref b)    { return three(m, AIR_I_BINOP, a, b, op); }
air_ref air_cast(air_module *m, unsigned op, air_ref a, unsigned type) { return three(m, AIR_I_CAST, a, type, op); }
air_ref air_cmp(air_module *m, unsigned predicate, air_ref a, air_ref b) { return three(m, AIR_I_CMP, a, b, predicate); }
air_ref air_select(air_module *m, air_ref cond, air_ref a, air_ref b)  { return three(m, AIR_I_SELECT, a, b, cond); }

air_ref air_extract(air_module *m, air_ref vector, unsigned index)
{
   const air_ref at = air_i32(m, (int32_t)index);
   uint32_t *w = instruction(m, AIR_I_EXTRACT, 2);
   w[0] = vector; w[1] = at;
   return value(m);
}

air_ref air_insert(air_module *m, air_ref vector, air_ref scalar, unsigned index)
{
   return three(m, AIR_I_INSERT, vector, scalar, air_i32(m, (int32_t)index));
}

air_ref air_alloca(air_module *m, unsigned array_type)
{
   const air_ref one = air_i32(m, 1);
   uint32_t *w = instruction(m, AIR_I_ALLOCA, 2);
   w[0] = array_type + 1; w[1] = one;
   return value(m);
}

air_ref air_element(air_module *m, air_ref array, air_ref index)
{
   return three(m, AIR_I_ELEMENT, array, air_i32(m, 0), index);
}

/* an alignment as bitcode has it: its logarithm plus one */
static uint32_t aligned(unsigned bytes) { return bytes >= 16 ? 5 : bytes >= 8 ? 4 : 3; }

air_ref air_load(air_module *m, air_ref pointer, unsigned align)
{
   uint32_t *w = instruction(m, AIR_I_LOAD, 2);
   w[0] = pointer; w[1] = aligned(align);
   return value(m);
}

void air_store(air_module *m, air_ref pointer, air_ref v, unsigned align)
{
   uint32_t *w = instruction(m, AIR_I_STORE, 3);
   w[0] = pointer; w[1] = v; w[2] = aligned(align);
}

air_ref air_row(air_module *m, air_ref buffer, air_ref index)
{
   uint32_t *w = instruction(m, AIR_I_ROW, 2);
   w[0] = buffer; w[1] = index;
   return air_load(m, value(m), 16);
}

air_ref air_word(air_module *m, air_ref words, air_ref index)
{
   uint32_t *w = instruction(m, AIR_I_ROW, 2);
   w[0] = words; w[1] = index;
   return value(m);
}

air_ref air_shared_word(air_module *m)
{
   if (m->air_n_shared >= AIR_MAX_SHARED)
   {
      m->air_overflow = 1;
      return AIR_REF_SHARED;
   }
   m->air_words_too = 1;
   (void)air_undef(m, AIR_T_I32); /* what it holds at first */
   return AIR_REF_SHARED | m->air_n_shared++;
}

air_ref air_call(air_module *m, unsigned fn, const air_ref *args, unsigned count)
{
   uint32_t *w = instruction(m, AIR_I_CALL, 1 + count);
   w[0] = fn;
   if (count)
      memcpy(w + 1, args, count * sizeof(*args));
   m->air_fn_used[fn] = 1;
   if (fn >= AIR_FN_BASE_COUNT)
      m->air_words_too = 1;
   if (air_fns[fn].air_sig[0] == 'v')
      return AIR_NONE;
   if (texture_access(fn) >= 0)
   {
      if (metal_version(m) >= 23)
      {
         /* the colour, of the two things the call returns */
         const air_ref both = value(m);
         w = instruction(m, AIR_I_FIRST, 1);
         w[0] = both;
         m->air_n_pairs++;
      }
      else
         m->air_n_plain++;
   }
   return value(m);
}

air_ref air_atomic(air_module *m, unsigned fn, air_ref pointer, air_ref v)
{
   air_ref args[5];
   args[0] = pointer;
   args[1] = v;
   args[2] = air_i32(m, 0);
   args[3] = air_i32(m, fn >= AIR_FN_SHARED_ADD ? 1 : 2);
   args[4] = air_i1(m, 1);
   return air_call(m, fn, args, 5);
}

void air_barrier(air_module *m, int memory)
{
   air_ref args[2];
   args[0] = air_i32(m, memory);
   args[1] = air_i32(m, 1);
   air_call(m, AIR_FN_BARRIER, args, 2);
}

air_ref air_convert(air_module *m, unsigned fn, air_ref a)
{
   if ((a & AIR_REF_KIND) == AIR_REF_CONST)
   {
      const air_constant *k = &m->air_constants[a & AIR_REF_INDEX];
      const int from_float = fn == AIR_FN_S32_OF_F32 || fn == AIR_FN_U32_OF_F32;
      float f;
      if (k->air_kind == (from_float ? AIR_K_FLOAT : AIR_K_INT))
      {
         if (!from_float)
         {
            uint32_t bits;
            f = fn == AIR_FN_F32_OF_S32 ? (float)(int32_t)k->air_bits : (float)k->air_bits;
            memcpy(&bits, &f, sizeof(bits));
            return air_f32(m, bits);
         }
         memcpy(&f, &k->air_bits, sizeof(f));
         /* (what does not fit is left to Metal) */
         if (fn == AIR_FN_S32_OF_F32 && f > -2147483648.f && f < 2147483648.f)
            return air_i32(m, (int32_t)f);
         if (fn == AIR_FN_U32_OF_F32 && f >= 0.f && f < 4294967296.f)
            return air_i32(m, (int32_t)(uint32_t)f);
      }
   }
   return air_call(m, fn, &a, 1);
}

air_ref air_phi(air_module *m, unsigned type, air_ref a, unsigned block_a, air_ref b, unsigned block_b)
{
   uint32_t *w = instruction(m, AIR_I_PHI, 5);
   w[0] = type; w[1] = a; w[2] = block_a; w[3] = b; w[4] = block_b;
   return value(m);
}

air_ref air_phi_list(air_module *m, unsigned type, unsigned count, uint32_t *list)
{
   uint32_t *w = instruction(m, AIR_I_PHI_LIST, 1 + 2 * count);
   unsigned i;
   w[0] = type;
   for (i = 0; i < 2 * count; i++)
      w[1 + i] = 0;
   *list = (uint32_t)(w + 1 - m->air_words);
   return value(m);
}

void air_phi_from(air_module *m, uint32_t list, unsigned at, air_ref v, unsigned block)
{
   m->air_words[list + 2 * at]     = v;
   m->air_words[list + 2 * at + 1] = block;
}

void air_switch(air_module *m, air_ref v, unsigned block_default, unsigned count, uint32_t *list)
{
   uint32_t *w = instruction(m, AIR_I_SWITCH, 2 + 2 * count);
   unsigned i;
   w[0] = v; w[1] = block_default;
   for (i = 0; i < 2 * count; i++)
      w[2 + i] = 0;
   *list = (uint32_t)(w + 2 - m->air_words);
   m->air_n_blocks++;
}

void air_switch_case(air_module *m, uint32_t list, unsigned at, int32_t v, unsigned block)
{
   m->air_words[list + 2 * at]     = air_i32(m, v);
   m->air_words[list + 2 * at + 1] = block;
}

void air_unreachable(air_module *m)
{
   instruction(m, AIR_I_UNREACHABLE, 0);
   m->air_n_blocks++;
}

void air_br(air_module *m, unsigned block)
{
   uint32_t *w = instruction(m, AIR_I_BR, 1);
   w[0] = block;
   m->air_n_blocks++;
}

void air_br_if(air_module *m, air_ref cond, unsigned block_true, unsigned block_false)
{
   uint32_t *w = instruction(m, AIR_I_BR_IF, 3);
   w[0] = block_true; w[1] = block_false; w[2] = cond;
   m->air_n_blocks++;
}

void air_ret(air_module *m, const air_ref *results)
{
   air_ref whole;
   uint32_t *w;
   unsigned i;
   if (m->air_stage == 5)
   {
      instruction(m, AIR_I_RET, 0);
      m->air_n_blocks++;
      return;
   }
   if (!m->air_n_outs)
      m->air_overflow = 1;     /* a function with no result is none of ours */
   if (returns_plain(m))
      whole = results[0];
   else
   {
      whole = air_undef(m, AIR_T_VOID); /* (the structure's: air_finish) */
      for (i = 0; i < m->air_n_outs; i++)
         whole = three(m, AIR_I_PUT, whole, results[i], i);
   }
   w = instruction(m, AIR_I_RET, 1);
   w[0] = whole;
   m->air_n_blocks++;
}

/* ---- the bitstream ---- */

static void put_bits(air_stream *s, uint32_t v, unsigned n)
{
   s->air_cur |= v << s->air_n_cur;
   if (s->air_n_cur + n < 32)
   {
      s->air_n_cur += n;
      return;
   }
   if (s->air_at + 4 > s->air_end)
   {
      s->air_overflow = 1;
      s->air_at = s->air_end - 4;
   }
   s->air_at[0] = (uint8_t)s->air_cur;
   s->air_at[1] = (uint8_t)(s->air_cur >> 8);
   s->air_at[2] = (uint8_t)(s->air_cur >> 16);
   s->air_at[3] = (uint8_t)(s->air_cur >> 24);
   s->air_at += 4;
   s->air_cur = s->air_n_cur ? v >> (32 - s->air_n_cur) : 0;
   s->air_n_cur = (s->air_n_cur + n) & 31;
}

static void put_vbr(air_stream *s, uint64_t v, unsigned n)
{
   const uint32_t top = 1u << (n - 1);
   while (v >= top)
   {
      put_bits(s, ((uint32_t)v & (top - 1)) | top, n);
      v >>= n - 1;
   }
   put_bits(s, (uint32_t)v, n);
}

static void align32(air_stream *s)
{
   if (s->air_n_cur)
      put_bits(s, 0, 32 - s->air_n_cur);
}

static void put_le32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)v;
   p[1] = (uint8_t)(v >> 8);
   p[2] = (uint8_t)(v >> 16);
   p[3] = (uint8_t)(v >> 24);
}

static void enter_block(air_stream *s, unsigned id, unsigned width)
{
   put_bits(s, 1, s->air_width); /* ENTER_SUBBLOCK */
   put_vbr(s, id, 8);
   put_vbr(s, width, 4);
   align32(s);
   s->air_blocks[s->air_depth].air_size  = s->air_at;
   s->air_blocks[s->air_depth].air_width = s->air_width;
   s->air_depth++;
   s->air_width = width;
   put_bits(s, 0, 32); /* its words, at the end */
}

static void exit_block(air_stream *s)
{
   uint8_t *size;
   put_bits(s, 0, s->air_width); /* END_BLOCK */
   align32(s);
   s->air_depth--;
   size = s->air_blocks[s->air_depth].air_size;
   put_le32(size, (uint32_t)(s->air_at - size) / 4 - 1);
   s->air_width = s->air_blocks[s->air_depth].air_width;
}

/* an unabbreviated record: its operands follow, each through put_op */
static void record(air_stream *s, unsigned code, unsigned operands)
{
   put_bits(s, 3, s->air_width); /* UNABBREV_RECORD */
   put_vbr(s, code, 6);
   put_vbr(s, operands, 6);
}

static void put_op(air_stream *s, uint64_t v) { put_vbr(s, v, 6); }

static void record1(air_stream *s, unsigned code, uint64_t a)
{
   record(s, code, 1);
   put_op(s, a);
}

static void record2(air_stream *s, unsigned code, uint64_t a, uint64_t b)
{
   record(s, code, 2);
   put_op(s, a);
   put_op(s, b);
}

static void record_string(air_stream *s, unsigned code, const char *text)
{
   size_t i, n = strlen(text);
   record(s, code, (unsigned)n);
   for (i = 0; i < n; i++)
      put_op(s, (uint8_t)text[i]);
}

/* ---- the module ---- */

/* bitcode's blocks and records, those of LLVM 3.5 */
enum
{
   BLOCK_MODULE = 8, BLOCK_PARAMATTR = 9, BLOCK_PARAMATTR_GROUP = 10, BLOCK_CONSTANTS = 11, BLOCK_FUNCTION = 12,
   BLOCK_VALUE_SYMTAB = 14, BLOCK_METADATA = 15, BLOCK_TYPE = 17
};
enum
{
   MODULE_VERSION = 1, MODULE_TRIPLE = 2, MODULE_DATALAYOUT = 3, MODULE_GLOBALVAR = 7, MODULE_FUNCTION = 8,
   PARAMATTR_ENTRY = 2, PARAMATTR_GROUP_ENTRY = 3,
   TYPE_NUMENTRY = 1, TYPE_VOID = 2, TYPE_FLOAT = 3, TYPE_OPAQUE = 6, TYPE_INTEGER = 7, TYPE_POINTER = 8,
   TYPE_VECTOR = 12, TYPE_ARRAY = 11, TYPE_METADATA = 16, TYPE_STRUCT_ANON = 18, TYPE_STRUCT_NAME = 19,
   TYPE_FUNCTION = 21,
   CST_SETTYPE = 1, CST_NULL = 2, CST_UNDEF = 3, CST_INTEGER = 4, CST_FLOAT = 6, CST_DATA = 22,
   MD_STRING = 1, MD_NAME = 4, MD_NODE = 8, MD_NAMED_NODE = 10,
   VST_ENTRY = 1,
   FUNC_DECLAREBLOCKS = 1, FUNC_BINOP = 2, FUNC_CAST = 3, FUNC_EXTRACTELT = 6, FUNC_EXTRACTVAL = 26, FUNC_INSERTELT = 7,
   FUNC_RET = 10, FUNC_BR = 11, FUNC_SWITCH = 12, FUNC_UNREACHABLE = 15, FUNC_PHI = 16, FUNC_ALLOCA = 19, FUNC_LOAD = 20, FUNC_STORE = 24,
   FUNC_INSERTVAL = 27, FUNC_CMP2 = 28, FUNC_VSELECT = 29, FUNC_INBOUNDS_GEP = 30, FUNC_CALL = 34
};
/* attributes */
enum { ATTR_NOCAPTURE = 11, ATTR_NODUPLICATE = 12, ATTR_NOUNWIND = 18, ATTR_READNONE = 20, ATTR_READONLY = 21 };
/* attribute groups: these, then one for each argument's place, what is
 * only read through it, then one for each that may be written */
enum
{
   GROUP_MAIN = 1, GROUP_MATH, GROUP_READS, GROUP_DISCARD, GROUP_QUERIES, GROUP_ARG,
   GROUP_WRITTEN = GROUP_ARG + AIR_MAX_ARGS, GROUP_NOUNWIND = GROUP_WRITTEN + AIR_MAX_ARGS
};

static unsigned sig_type(char c)
{
   switch (c)
   {
      case 'f': return AIR_T_F1;
      case 'i': return AIR_T_I32;
      case 'b': return AIR_T_I1;
      case 'U': return AIR_T_F2;
      case 'I': return AIR_T_I2;
      case 'F': return AIR_T_F4;
      case 'J': return AIR_T_I4;
      case 'T': return AIR_T_TEX;
      case 'M': return AIR_T_TEX_MS;
      case 'S': return AIR_T_SAMPLER;
      case 'A': return AIR_T_TEX_ARRAY;
      case 'P': return AIR_T_WORDS_DEVICE;
      case 'L': return AIR_T_WORDS_SHARED;
      default: break;
   }
   return AIR_T_VOID;
}

static void group(air_stream *s, unsigned id, uint32_t where, unsigned a, unsigned b, unsigned c)
{
   record(s, PARAMATTR_GROUP_ENTRY, 2 + (a ? 2 : 0) + (b ? 2 : 0) + (c ? 2 : 0));
   put_op(s, id);
   put_op(s, where);
   if (a) { put_op(s, 0); put_op(s, a); }
   if (b) { put_op(s, 0); put_op(s, b); }
   if (c) { put_op(s, 0); put_op(s, c); }
}

#define ATTR_FUNCTION 0xffffffffu /* what a group is of: an argument's number from 1, or this */

/* whether an argument is a pointer the function writes through */
static int is_written(const air_io *a)
{
   return (a->air_kind == AIR_ARG_WORDS && a->air_how == AIR_WORDS_READ_WRITE)
      || (a->air_kind == AIR_ARG_TEXTURE && (a->air_how & 8));
}

static void write_attributes(air_module *m)
{
   /* what Apple's compiler says of a function that is not to be made fast
    * at the cost of what it computes */
   static const char *const pairs[11][2] = {
      { "correctly-rounded-divide-sqrt-fp-math", "false" }, { "disable-tail-calls", "false" },
      { "less-precise-fpmad", "false" }, { "no-infs-fp-math", "false" }, { "no-jump-tables", "false" },
      { "no-nans-fp-math", "false" }, { "no-signed-zeros-fp-math", "false" }, { "no-trapping-math", "true" },
      { "stack-protector-buffer-size", "8" }, { "unsafe-fp-math", "false" }, { "use-soft-float", "false" }
   };
   air_stream *s = &m->air_s;
   const int fragment = m->air_stage != 0; /* or a kernel */
   unsigned i, k, n = fragment ? 6 : 4, args = 0;
   size_t c;

   enter_block(s, BLOCK_PARAMATTR_GROUP, 3);
   for (i = 0; i < 11; i++)
      n += 3 + (unsigned)(strlen(pairs[i][0]) + strlen(pairs[i][1]));
   record(s, PARAMATTR_GROUP_ENTRY, n);
   put_op(s, GROUP_MAIN);
   put_op(s, ATTR_FUNCTION);
   if (fragment)
   {
      put_op(s, 0);
      put_op(s, ATTR_NODUPLICATE);
   }
   put_op(s, 0);
   put_op(s, ATTR_NOUNWIND);
   for (i = 0; i < 11; i++)
   {
      put_op(s, 4); /* a name and a value, each ended by a zero */
      for (k = 0; k < 2; k++)
         for (c = 0; c <= strlen(pairs[i][k]); c++)
            put_op(s, (uint8_t)pairs[i][k][c]);
   }
   group(s, GROUP_MATH, ATTR_FUNCTION, ATTR_NOUNWIND, ATTR_READNONE, 0);
   group(s, GROUP_READS, ATTR_FUNCTION, ATTR_NODUPLICATE, ATTR_NOUNWIND, ATTR_READONLY);
   group(s, GROUP_DISCARD, ATTR_FUNCTION, ATTR_NODUPLICATE, ATTR_NOUNWIND, 0);
   group(s, GROUP_QUERIES, ATTR_FUNCTION, ATTR_NOUNWIND, ATTR_READONLY, 0);
   for (i = 0; i < AIR_MAX_ARGS; i++)
      if (i < 2 || (i < m->air_n_args && m->air_args[i].air_kind >= AIR_ARG_BUFFER))
         group(s, GROUP_ARG + i, i + 1, ATTR_NOCAPTURE, ATTR_READONLY, 0);
   if (m->air_words_too)
   {
      for (i = 0; i < AIR_MAX_ARGS; i++)
         if (!i || (i < m->air_n_args && is_written(&m->air_args[i])))
            group(s, GROUP_WRITTEN + i, i + 1, ATTR_NOCAPTURE, 0, 0);
      group(s, GROUP_NOUNWIND, ATTR_FUNCTION, ATTR_NOUNWIND, 0, 0);
   }
   exit_block(s);

   enter_block(s, BLOCK_PARAMATTR, 3);
   for (i = 0; i < m->air_n_args; i++)
      args += m->air_args[i].air_kind >= AIR_ARG_BUFFER;
   record(s, PARAMATTR_ENTRY, args + 1); /* AIR_A_MAIN */
   for (i = 0; i < m->air_n_args; i++)
      if (m->air_args[i].air_kind >= AIR_ARG_BUFFER)
         put_op(s, (is_written(&m->air_args[i]) ? GROUP_WRITTEN : GROUP_ARG) + i);
   put_op(s, GROUP_MAIN);
   record1(s, PARAMATTR_ENTRY, GROUP_MATH);
   record(s, PARAMATTR_ENTRY, 3);                        /* AIR_A_SAMPLE */
   put_op(s, GROUP_ARG); put_op(s, GROUP_ARG + 1); put_op(s, GROUP_READS);
   record2(s, PARAMATTR_ENTRY, GROUP_ARG, GROUP_READS);  /* AIR_A_READ */
   record1(s, PARAMATTR_ENTRY, GROUP_DISCARD);
   record2(s, PARAMATTR_ENTRY, GROUP_ARG, GROUP_QUERIES); /* AIR_A_QUERY */
   record1(s, PARAMATTR_ENTRY, GROUP_READS);
   record1(s, PARAMATTR_ENTRY, GROUP_QUERIES);
   if (m->air_words_too)
   {
      record2(s, PARAMATTR_ENTRY, GROUP_WRITTEN, GROUP_DISCARD);  /* AIR_A_WRITE */
      if (metal_version(m) >= 20)                                 /* AIR_A_ATOMIC */
         record1(s, PARAMATTR_ENTRY, GROUP_NOUNWIND);
      else
         record2(s, PARAMATTR_ENTRY, GROUP_WRITTEN, GROUP_NOUNWIND);
      record1(s, PARAMATTR_ENTRY, GROUP_NOUNWIND);
   }
   exit_block(s);
}

static void write_types(air_module *m)
{
   air_stream *s = &m->air_s;
   const int metal = metal_version(m);
   unsigned fn, i;

   enter_block(s, BLOCK_TYPE, 4);
   record1(s, TYPE_NUMENTRY, AIR_T_COUNT(m));
   record(s, TYPE_VOID, 0);
   record(s, TYPE_FLOAT, 0);
   for (i = 2; i <= 4; i++)
      record2(s, TYPE_VECTOR, i, AIR_T_F1);
   record1(s, TYPE_INTEGER, 32);
   for (i = 2; i <= 4; i++)
      record2(s, TYPE_VECTOR, i, AIR_T_I32);
   record1(s, TYPE_INTEGER, 1);
   record2(s, TYPE_POINTER, AIR_T_F4, 2);
   record_string(s, TYPE_STRUCT_NAME, "struct._texture_2d_t");
   record1(s, TYPE_OPAQUE, 0);
   record2(s, TYPE_POINTER, AIR_T_TEX_STRUCT, 1);
   record_string(s, TYPE_STRUCT_NAME, "struct._texture_2d_ms_t");
   record1(s, TYPE_OPAQUE, 0);
   record2(s, TYPE_POINTER, AIR_T_TEX_MS_STRUCT, 1);
   record_string(s, TYPE_STRUCT_NAME, "struct._sampler_t");
   record1(s, TYPE_OPAQUE, 0);
   record2(s, TYPE_POINTER, AIR_T_SAMPLER_STRUCT, 2);
   record2(s, TYPE_ARRAY, 1, AIR_T_F1);
   record2(s, TYPE_ARRAY, 2, AIR_T_I32);
   record(s, TYPE_METADATA, 0);
   for (i = 0; i < m->air_n_arrays; i++)
   {
      record2(s, TYPE_ARRAY, m->air_arrays[i].air_length, m->air_arrays[i].air_element);
      record2(s, TYPE_POINTER, AIR_T_FIXED + 2 * i, 0);
   }
   record(s, TYPE_STRUCT_ANON, 1 + m->air_n_outs);
   put_op(s, 1); /* packed */
   for (i = 0; i < m->air_n_outs; i++)
      put_op(s, m->air_outs[i].air_type);
   if (m->air_words_too)
   {
      for (i = 1; i <= 3; i++) /* AIR_T_WORDS_DEVICE, _CONSTANT, _SHARED */
         record2(s, TYPE_POINTER, AIR_T_I32, i);
      record_string(s, TYPE_STRUCT_NAME, "struct._texture_2d_array_t");
      record1(s, TYPE_OPAQUE, 0);
      record2(s, TYPE_POINTER, type_number(m, AIR_T_TEX_ARRAY_STRUCT), 1);
   }
   if (m->air_n_pairs)
   {
      record1(s, TYPE_INTEGER, 8);
      record(s, TYPE_STRUCT_ANON, 3);
      put_op(s, 0); put_op(s, AIR_T_F4); put_op(s, AIR_T_PAIRS(m));
      record(s, TYPE_STRUCT_ANON, 3);
      put_op(s, 0); put_op(s, AIR_T_I4); put_op(s, AIR_T_PAIRS(m));
   }
   for (fn = 0; fn < AIR_N_FNS(m); fn++)
   {
      if (fn == AIR_FN_MAIN)
      {
         record(s, TYPE_FUNCTION, 2 + m->air_n_args);
         put_op(s, 0); /* not variadic */
         put_op(s, m->air_stage == 5 ? (unsigned)AIR_T_VOID : returns_plain(m) ? m->air_outs[0].air_type : AIR_T_RESULTS(m));
         for (i = 0; i < m->air_n_args; i++)
            put_op(s, type_number(m, m->air_args[i].air_type));
      }
      else
      {
         const char *sig = air_fns[fn].air_sig;
         const unsigned n = (unsigned)strlen(sig);
         const int access = metal >= 20 && texture_access(fn) >= 0;
         const int least = metal >= 23 && fn == AIR_FN_SAMPLE;
         record(s, TYPE_FUNCTION, 1 + n + least + (access ? 1 : 0));
         put_op(s, 0);
         for (i = 0; i < n; i++)
            if (!i && access && m->air_n_pairs && sig[0] != 'v')
               put_op(s, AIR_T_PAIRS(m) + (sig[0] == 'F' ? 1 : 2));
            else
               put_op(s, type_number(m, sig_type(sig[i])));
         if (least)
            put_op(s, AIR_T_F1);
         if (access)
            put_op(s, AIR_T_I32);
      }
      record2(s, TYPE_POINTER, AIR_T_FN(m, fn), 0);
   }
   exit_block(s);
}

/* The shared words, then the functions declared: main, then those called.
 * The functions' value numbers. */
static unsigned fn_value(const air_module *m, unsigned fn)
{
   unsigned i, n = m->air_n_shared;
   for (i = 0; i < fn; i++)
      if (i == AIR_FN_MAIN || m->air_fn_used[i])
         n++;
   return n;
}

static void write_functions(air_module *m)
{
   air_stream *s = &m->air_s;
   unsigned fn, i;
   for (i = 0; i < m->air_n_shared; i++)
   {
      /* pointer type, a constant?, its first value plus one, internal,
       * aligned to 4, no section */
      record(s, MODULE_GLOBALVAR, 6);
      put_op(s, type_number(m, AIR_T_WORDS_SHARED));
      put_op(s, 0);
      put_op(s, fn_value(m, AIR_FN_COUNT) + (air_undef(m, AIR_T_I32) & AIR_REF_INDEX) + 1);
      put_op(s, 3);
      put_op(s, 3);
      put_op(s, 0);
   }
   for (fn = 0; fn < AIR_FN_COUNT; fn++)
   {
      if (fn != AIR_FN_MAIN && !m->air_fn_used[fn])
         continue;
      /* type, calling convention, a declaration, linkage, attributes, then
       * the rest, all default */
      record(s, MODULE_FUNCTION, 13);
      put_op(s, AIR_T_FN(m, fn) + 1);
      put_op(s, 0);
      put_op(s, fn != AIR_FN_MAIN);
      put_op(s, 0);
      put_op(s, air_fns[fn].air_declared);
      for (i = 5; i < 13; i++)
         put_op(s, 0);
   }
}

static void write_constants(air_module *m)
{
   air_stream *s = &m->air_s;
   unsigned i, type = 0xffffffffu;
   enter_block(s, BLOCK_CONSTANTS, 4);
   for (i = 0; i < m->air_n_constants; i++)
   {
      const air_constant *k = &m->air_constants[i];
      /* (the results' structure is only known now) */
      const unsigned t = k->air_type == AIR_T_VOID ? AIR_T_RESULTS(m) : k->air_type;
      if (t != type)
      {
         type = t;
         record1(s, CST_SETTYPE, type);
      }
      if (k->air_kind == AIR_K_UNDEF)
         record(s, CST_UNDEF, 0);
      else if (k->air_kind == AIR_K_ZERO)
         record(s, CST_NULL, 0);
      else if (k->air_kind == AIR_K_FLOAT)
         record1(s, CST_FLOAT, k->air_bits);
      else if (k->air_kind == AIR_K_SDK)
         record2(s, CST_DATA, k->air_bits >> 8, k->air_bits & 0xffu);
      else
      {
         /* sign and magnitude, the sign lowest */
         const int32_t v = (int32_t)k->air_bits;
         record1(s, CST_INTEGER, v >= 0 ? (uint64_t)v << 1 : ((uint64_t)(-(int64_t)v) << 1) | 1);
      }
   }
   exit_block(s);
}

/* ---- metadata: written twice, first for the constants it names ---- */

static air_md md_string(air_module *m, const char *text)
{
   air_md r;
   if (!m->air_md_dry)
      record_string(&m->air_s, MD_STRING, text);
   r.air_type  = AIR_T_METADATA;
   r.air_value = m->air_n_md++;
   return r;
}

static air_md md_constant(air_module *m, unsigned type, air_ref ref)
{
   air_md r;
   r.air_type  = type;
   r.air_value = fn_value(m, AIR_FN_COUNT) + (ref & AIR_REF_INDEX);
   return r;
}

static air_md md_i32(air_module *m, int32_t v) { return md_constant(m, AIR_T_I32, air_i32(m, v)); }

static air_md md_node(air_module *m, const air_md *f, unsigned count)
{
   air_md r;
   unsigned i;
   if (!m->air_md_dry)
   {
      record(&m->air_s, MD_NODE, 2 * count);
      for (i = 0; i < count; i++)
      {
         put_op(&m->air_s, f[i].air_type);
         put_op(&m->air_s, f[i].air_value);
      }
   }
   r.air_type  = AIR_T_METADATA;
   r.air_value = m->air_n_md++;
   return r;
}

static void md_named(air_module *m, const char *name, const air_md *nodes, unsigned count)
{
   unsigned i;
   if (m->air_md_dry)
      return;
   record_string(&m->air_s, MD_NAME, name);
   record(&m->air_s, MD_NAMED_NODE, count);
   for (i = 0; i < count; i++)
      put_op(&m->air_s, nodes[i].air_value);
}

static air_md md_strings(air_module *m, const char *text)
{
   air_md f = md_string(m, text);
   return md_node(m, &f, 1);
}

static const char *type_name(unsigned type)
{
   switch (type)
   {
      case AIR_T_F1:  return "float";
      case AIR_T_F2:  return "float2";
      case AIR_T_F3:  return "float3";
      case AIR_T_I32: return "int";
      case AIR_T_I2:  return "int2";
      case AIR_T_I3:  return "int3";
      case AIR_T_I4:  return "int4";
      default: break;
   }
   return "float4";
}

/* @name with the number @n in it, where it has a # */
static const char *numbered(char *out, const char *name, unsigned n)
{
   char *p = out;
   for (; *name; name++)
   {
      if (*name != '#')
         *p++ = *name;
      else
      {
         if (n >= 10)
            *p++ = (char)('0' + n / 10 % 10);
         *p++ = (char)('0' + n % 10);
      }
   }
   *p = 0;
   return out;
}

static air_md md_out(air_module *m, const air_io *o)
{
   air_md f[AIR_MAX_FIELDS];
   char name[32];
   unsigned n = 0;
   switch (o->air_kind)
   {
      case AIR_OUT_POSITION:
         f[n++] = md_string(m, "air.position");
         break;
      case AIR_OUT_VARYING:
         f[n++] = md_string(m, "air.vertex_output");
         f[n++] = md_string(m, numbered(name, "user(locn#)", o->air_where));
         break;
      case AIR_OUT_CLIP:
         f[n++] = md_string(m, "air.clip_distance");
         f[n++] = md_string(m, "air.clip_distance_array_size");
         f[n++] = md_i32(m, 1);
         break;
      case AIR_OUT_COLOR:
         f[n++] = md_string(m, "air.render_target");
         f[n++] = md_i32(m, o->air_where);
         if (metal_version(m) >= 20)
            f[n++] = md_i32(m, 0);
         break;
      default:
         f[n++] = md_string(m, "air.depth");
         f[n++] = md_string(m, "air.depth_qualifier");
         f[n++] = md_string(m, "air.any");
         break;
   }
   f[n++] = md_string(m, "air.arg_type_name");
   f[n++] = md_string(m, o->air_kind == AIR_OUT_CLIP ? "float" : o->air_kind == AIR_OUT_COLOR && o->air_how ? "uint4"
         : type_name(o->air_type));
   if (!returns_plain(m)) /* (a colour returned as it is has no name) */
   {
      f[n++] = md_string(m, "air.arg_name");
      f[n++] = md_string(m, o->air_kind == AIR_OUT_POSITION ? "position" : o->air_kind == AIR_OUT_CLIP ? "clip"
            : o->air_kind == AIR_OUT_DEPTH ? "depth" : numbered(name, "out#", o->air_where));
   }
   return md_node(m, f, n);
}

static air_md md_arg(air_module *m, unsigned number)
{
   const air_io *a = &m->air_args[number];
   air_md f[AIR_MAX_FIELDS];
   char name[32];
   const char *type = type_name(a->air_type), *what = "in#";
   unsigned n = 0, called = number;
   f[n++] = md_i32(m, (int32_t)number);
   switch (a->air_kind)
   {
      case AIR_ARG_ATTRIBUTE:
         f[n++] = md_string(m, "air.vertex_input");
         f[n++] = md_string(m, "air.location_index");
         f[n++] = md_i32(m, a->air_where);
         f[n++] = md_i32(m, 1);
         break;
      case AIR_ARG_VARYING:
         f[n++] = md_string(m, "air.fragment_input");
         f[n++] = md_string(m, numbered(name, "user(locn#)", a->air_where));
         if (a->air_how == AIR_FLAT)
            f[n++] = md_string(m, "air.flat");
         else
         {
            f[n++] = md_string(m, "air.center");
            f[n++] = md_string(m, a->air_how == AIR_LINEAR ? "air.no_perspective" : "air.perspective");
         }
         break;
      case AIR_ARG_FRAG_COORD:
         f[n++] = md_string(m, "air.position");
         f[n++] = md_string(m, "air.center");
         f[n++] = md_string(m, "air.no_perspective");
         break;
      case AIR_ARG_COLOR:
         f[n++] = md_string(m, "air.render_target");
         f[n++] = md_i32(m, a->air_where);
         if (metal_version(m) >= 20)
            f[n++] = md_i32(m, 0);
         what = "color#";
         called = a->air_where;
         break;
      case AIR_ARG_VERTEX_ID:
         f[n++] = md_string(m, "air.vertex_id");
         type = "uint";
         break;
      case AIR_ARG_THREAD:
      {
         static const char *const names[4] = {
            "air.thread_position_in_grid", "air.threadgroup_position_in_grid", "air.thread_position_in_threadgroup",
            "air.thread_index_in_threadgroup"
         };
         f[n++] = md_string(m, names[a->air_where]);
         type = a->air_where == AIR_THREAD_INDEX_IN_THREADGROUP ? "uint" : "uint3";
         break;
      }
      case AIR_ARG_WORDS:
         f[n++] = md_string(m, "air.buffer");
         f[n++] = md_string(m, "air.location_index");
         f[n++] = md_i32(m, a->air_where);
         f[n++] = md_i32(m, 1);
         f[n++] = md_string(m, a->air_how == AIR_WORDS_READ_WRITE ? "air.read_write" : "air.read");
         f[n++] = md_string(m, "air.arg_type_size");
         f[n++] = md_i32(m, 4);
         f[n++] = md_string(m, "air.arg_type_align_size");
         f[n++] = md_i32(m, 4);
         type = "uint";
         what = "buffer#";
         called = a->air_where;
         break;
      case AIR_ARG_BUFFER:
         f[n++] = md_string(m, "air.buffer");
         f[n++] = md_string(m, "air.location_index");
         f[n++] = md_i32(m, a->air_where);
         f[n++] = md_i32(m, 1);
         f[n++] = md_string(m, "air.read");
         f[n++] = md_string(m, "air.arg_type_size");
         f[n++] = md_i32(m, 16);
         f[n++] = md_string(m, "air.arg_type_align_size");
         f[n++] = md_i32(m, 16);
         what = "buffer#";
         called = a->air_where;
         break;
      case AIR_ARG_TEXTURE:
         f[n++] = md_string(m, "air.texture");
         f[n++] = md_string(m, "air.location_index");
         f[n++] = md_i32(m, a->air_where);
         f[n++] = md_i32(m, 1);
         f[n++] = md_string(m, (a->air_how & 1) ? "air.read" : (a->air_how & 8) ? "air.write" : "air.sample");
         type = (a->air_how & 4) ? ((a->air_how & 2) ? "texture2d_array<uint, sample>" : "texture2d_array<float, sample>")
            : (a->air_how & 8) ? ((a->air_how & 2) ? "texture2d<uint, write>" : "texture2d<float, write>")
            : (a->air_how & 1) ? "texture2d_ms<float, read>"
            : (a->air_how & 2) ? "texture2d<uint, sample>" : "texture2d<float, sample>";
         what = "texture#";
         called = a->air_where;
         break;
      default:
         f[n++] = md_string(m, "air.sampler");
         f[n++] = md_string(m, "air.location_index");
         f[n++] = md_i32(m, a->air_where);
         f[n++] = md_i32(m, 1);
         type = "sampler";
         what = "sampler#";
         called = a->air_where;
         break;
   }
   f[n++] = md_string(m, "air.arg_type_name");
   f[n++] = md_string(m, type);
   f[n++] = md_string(m, "air.arg_name");
   f[n++] = md_string(m, numbered(name, what, called));
   return md_node(m, f, n);
}

static void write_metadata(air_module *m, int dry)
{
   air_md f[8], flags[2], ident, version, language, options[3], entry;
   air_md outs[AIR_MAX_OUTS], args[AIR_MAX_ARGS];
   const int metal = metal_version(m);
   unsigned i;

   m->air_md_dry = dry;
   m->air_n_md = 0;
   if (!dry)
      enter_block(&m->air_s, BLOCK_METADATA, 3);

   f[0] = md_i32(m, 2);
   f[1] = md_string(m, "SDK Version");
   f[2] = md_constant(m, AIR_T_SDK, constant(m, AIR_T_SDK, AIR_K_SDK,
            AIR_IS_IOS(m->air_system) ? 14u << 8 | 2u : 11u << 8 | 1u));
   flags[0] = md_node(m, f, 3);
   f[0] = md_i32(m, 1);
   f[1] = md_string(m, "wchar_size");
   f[2] = md_i32(m, 4);
   flags[1] = md_node(m, f, 3);
   ident = md_strings(m, "parallel-n64 air_writer.c");
   f[0] = md_i32(m, metal >= 20 ? 2 : 1);
   f[1] = md_i32(m, metal >= 20 ? metal - 20 : 8);
   f[2] = md_i32(m, 0);
   version = md_node(m, f, 3);
   f[0] = md_string(m, "Metal");
   f[1] = md_i32(m, metal / 10);
   f[2] = md_i32(m, metal % 10);
   f[3] = md_i32(m, 0);
   language = md_node(m, f, 4);
   options[0] = md_strings(m, "air.compile.denorms_disable");
   options[1] = md_strings(m, "air.compile.fast_math_disable");
   options[2] = md_strings(m, reads_colors(m) ? "air.compile.framebuffer_fetch_enable"
         : "air.compile.framebuffer_fetch_disable");
   for (i = 0; i < m->air_n_outs; i++)
      outs[i] = md_out(m, &m->air_outs[i]);
   for (i = 0; i < m->air_n_args; i++)
      args[i] = md_arg(m, i);
   f[0].air_type  = AIR_T_FN(m, AIR_FN_MAIN) + 1;
   f[0].air_value = fn_value(m, AIR_FN_MAIN);
   f[1] = md_node(m, outs, m->air_n_outs);
   f[2] = md_node(m, args, m->air_n_args);
   entry = md_node(m, f, 3);

   md_named(m, "llvm.module.flags", flags, 2);
   md_named(m, "llvm.ident", &ident, 1);
   md_named(m, "air.version", &version, 1);
   md_named(m, "air.language_version", &language, 1);
   md_named(m, "air.compile_options", options, 3);
   md_named(m, m->air_stage == 5 ? "air.kernel" : m->air_stage == 4 ? "air.fragment" : "air.vertex", &entry, 1);
   if (!dry)
      exit_block(&m->air_s);
}

static void write_symbols(air_module *m)
{
   air_stream *s = &m->air_s;
   unsigned fn;
   size_t i;
   enter_block(s, BLOCK_VALUE_SYMTAB, 4);
   for (fn = 0; fn < m->air_n_shared; fn++)
   {
      char name[16];
      numbered(name, "shared#", fn);
      record(s, VST_ENTRY, 1 + (unsigned)strlen(name));
      put_op(s, fn);
      for (i = 0; name[i]; i++)
         put_op(s, (uint8_t)name[i]);
   }
   for (fn = 0; fn < AIR_FN_COUNT; fn++)
   {
      const char *name = air_fns[fn].air_name;
      if (fn != AIR_FN_MAIN && !m->air_fn_used[fn])
         continue;
      record(s, VST_ENTRY, 1 + (unsigned)strlen(name));
      put_op(s, fn_value(m, fn));
      for (i = 0; name[i]; i++)
         put_op(s, (uint8_t)name[i]);
   }
   exit_block(s);
}

/* ---- the function's code ---- */

static void write_code(air_module *m)
{
   air_stream *s = &m->air_s;
   const int metal = metal_version(m);
   const unsigned first_const = fn_value(m, AIR_FN_COUNT);
   const unsigned first_arg   = first_const + m->air_n_constants;
   const unsigned first_value = first_arg + m->air_n_args;
   unsigned here = first_value;  /* the next result's number */
   uint32_t at = 0;

/* a value's number, and as an instruction names it: how far back it is */
#define NUMBER(ref) (((ref) & AIR_REF_KIND) == AIR_REF_CONST ? first_const + ((ref) & AIR_REF_INDEX) \
      : ((ref) & AIR_REF_KIND) == AIR_REF_ARG ? first_arg + ((ref) & AIR_REF_INDEX) \
      : ((ref) & AIR_REF_KIND) == AIR_REF_SHARED ? ((ref) & AIR_REF_INDEX) : first_value + (ref))
#define BACK(ref) (here - NUMBER(ref))

   enter_block(s, BLOCK_FUNCTION, 4);
   record1(s, FUNC_DECLAREBLOCKS, m->air_n_blocks);
   while (at < m->air_n_words)
   {
      const uint32_t code = AIR_I_CODE(m->air_words[at]), n = AIR_I_OPERANDS(m->air_words[at]);
      const uint32_t *w = &m->air_words[at + 1];
      unsigned i;
      at += 1 + n;
      switch (code)
      {
         case AIR_I_BINOP:
         case AIR_I_CMP:
            record(s, code == AIR_I_BINOP ? FUNC_BINOP : FUNC_CMP2, 3);
            put_op(s, BACK(w[0])); put_op(s, BACK(w[1])); put_op(s, w[2]);
            here++;
            break;
         case AIR_I_CAST:
            record(s, FUNC_CAST, 3);
            put_op(s, BACK(w[0])); put_op(s, w[1]); put_op(s, w[2]);
            here++;
            break;
         case AIR_I_SELECT:
         case AIR_I_INSERT:
         case AIR_I_ELEMENT:
            record(s, code == AIR_I_SELECT ? FUNC_VSELECT : code == AIR_I_INSERT ? FUNC_INSERTELT : FUNC_INBOUNDS_GEP, 3);
            put_op(s, BACK(w[0])); put_op(s, BACK(w[1])); put_op(s, BACK(w[2]));
            here++;
            break;
         case AIR_I_EXTRACT:
         case AIR_I_ROW:
            record2(s, code == AIR_I_EXTRACT ? FUNC_EXTRACTELT : FUNC_INBOUNDS_GEP, BACK(w[0]), BACK(w[1]));
            here++;
            break;
         case AIR_I_ALLOCA:
            /* (how many is a value's number itself, not how far back) */
            record(s, FUNC_ALLOCA, 4);
            put_op(s, w[0]); put_op(s, AIR_T_I32); put_op(s, NUMBER(w[1])); put_op(s, 5); /* 16 bytes */
            here++;
            break;
         case AIR_I_LOAD:
            record(s, FUNC_LOAD, 3);
            put_op(s, BACK(w[0])); put_op(s, w[1]); put_op(s, 0);
            here++;
            break;
         case AIR_I_STORE:
            record(s, FUNC_STORE, 4);
            put_op(s, BACK(w[0])); put_op(s, BACK(w[1])); put_op(s, w[2]); put_op(s, 0);
            break;
         case AIR_I_CALL:
         {
            const int access = metal >= 20 ? texture_access(w[0]) : -1;
            const int least = metal >= 23 && w[0] == AIR_FN_SAMPLE;
            record(s, FUNC_CALL, 2 + n + least + (access >= 0 ? 1 : 0));
            put_op(s, air_fns[w[0]].air_called);
            put_op(s, 0); /* calling convention */
            put_op(s, here - fn_value(m, w[0]));
            for (i = 1; i < n; i++)
               put_op(s, BACK(w[i]));
            if (least)
            {
               const uint32_t none = air_f32(m, 0);
               put_op(s, BACK(none));
            }
            if (access >= 0)
            {
               const uint32_t last = air_i32(m, access);
               put_op(s, BACK(last));
            }
            if (air_fns[w[0]].air_sig[0] != 'v')
               here++;
            break;
         }
         case AIR_I_FIRST:
            record2(s, FUNC_EXTRACTVAL, BACK(w[0]), 0);
            here++;
            break;
         case AIR_I_PHI:
            /* (these can be ahead, so they have a sign: never, here) */
            record(s, FUNC_PHI, 5);
            put_op(s, w[0]);
            put_op(s, (uint64_t)BACK(w[1]) << 1); put_op(s, w[2]);
            put_op(s, (uint64_t)BACK(w[3]) << 1); put_op(s, w[4]);
            here++;
            break;
         case AIR_I_PHI_LIST:
            record(s, FUNC_PHI, n);
            put_op(s, w[0]);
            for (i = 1; i < n; i += 2)
            {
               /* (the sign lowest: one ahead has it) */
               const uint32_t from = NUMBER(w[i]);
               put_op(s, from <= here ? (uint64_t)(here - from) << 1 : (uint64_t)(from - here) << 1 | 1);
               put_op(s, w[i + 1]);
            }
            here++;
            break;
         case AIR_I_SWITCH:
            /* (the cases are values' numbers themselves) */
            record(s, FUNC_SWITCH, 1 + n);
            put_op(s, AIR_T_I32); put_op(s, BACK(w[0])); put_op(s, w[1]);
            for (i = 2; i < n; i += 2)
            {
               put_op(s, NUMBER(w[i]));
               put_op(s, w[i + 1]);
            }
            break;
         case AIR_I_UNREACHABLE:
            record(s, FUNC_UNREACHABLE, 0);
            break;
         case AIR_I_BR:
            record1(s, FUNC_BR, w[0]);
            break;
         case AIR_I_BR_IF:
            record(s, FUNC_BR, 3);
            put_op(s, w[0]); put_op(s, w[1]); put_op(s, BACK(w[2]));
            break;
         case AIR_I_PUT:
         {
            const int clip = m->air_outs[w[2]].air_kind == AIR_OUT_CLIP;
            record(s, FUNC_INSERTVAL, clip ? 4 : 3);
            put_op(s, BACK(w[0])); put_op(s, BACK(w[1])); put_op(s, w[2]);
            if (clip)
               put_op(s, 0);
            here++;
            break;
         }
         default:
            if (!n)
            {
               record(s, FUNC_RET, 0);
               break;
            }
            record1(s, FUNC_RET, BACK(w[0]));
            break;
      }
   }
   exit_block(s);
#undef NUMBER
#undef BACK
}

/* ---- SHA-256, which the container has of the bitcode ---- */

static const uint32_t sha_k[64] = {
   0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
   0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
   0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
   0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
   0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
   0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
   0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
   0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

#define ROR(x, n) ((x) >> (n) | (x) << (32 - (n)))

static void sha_block(uint32_t *h, const uint8_t *p)
{
   uint32_t w[64], v[8];
   unsigned i;
   for (i = 0; i < 16; i++)
      w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
   for (; i < 64; i++)
   {
      const uint32_t a = w[i - 15], b = w[i - 2];
      w[i] = w[i - 16] + (ROR(a, 7) ^ ROR(a, 18) ^ a >> 3) + w[i - 7] + (ROR(b, 17) ^ ROR(b, 19) ^ b >> 10);
   }
   memcpy(v, h, sizeof(v));
   for (i = 0; i < 64; i++)
   {
      const uint32_t e = v[4], a = v[0];
      const uint32_t t1 = v[7] + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & v[5]) ^ (~e & v[6])) + sha_k[i] + w[i];
      const uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & v[1]) ^ (a & v[2]) ^ (v[1] & v[2]));
      v[7] = v[6]; v[6] = v[5]; v[5] = v[4]; v[4] = v[3] + t1;
      v[3] = v[2]; v[2] = v[1]; v[1] = v[0]; v[0] = t1 + t2;
   }
   for (i = 0; i < 8; i++)
      h[i] += v[i];
}

static void sha256_of(const uint8_t *data, size_t size, uint8_t *out)
{
   uint32_t h[8];
   uint8_t last[128];
   const size_t rest = size & 63, tail = rest < 56 ? 64 : 128;
   size_t i;
   h[0] = 0x6a09e667u; h[1] = 0xbb67ae85u; h[2] = 0x3c6ef372u; h[3] = 0xa54ff53au;
   h[4] = 0x510e527fu; h[5] = 0x9b05688cu; h[6] = 0x1f83d9abu; h[7] = 0x5be0cd19u;
   for (i = 0; i + 64 <= size; i += 64)
      sha_block(h, data + i);
   memset(last, 0, sizeof(last));
   memcpy(last, data + size - rest, rest);
   last[rest] = 0x80;
   for (i = 0; i < 8; i++)
      last[tail - 1 - i] = (uint8_t)((uint64_t)size * 8 >> (8 * i));
   for (i = 0; i < tail; i += 64)
      sha_block(h, last + i);
   for (i = 0; i < 32; i++)
      out[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i & 3)));
}

/* ---- the container ---- */

static uint8_t *put_le(uint8_t *p, uint64_t v, unsigned bytes)
{
   for (; bytes; bytes--, v >>= 8)
      *p++ = (uint8_t)v;
   return p;
}

static uint8_t *put_tag(uint8_t *p, const char *name, unsigned size)
{
   memcpy(p, name, 4);
   return put_le(p + 4, size, 2);
}

/* MTLDataType */
static unsigned data_type(unsigned type)
{
   if (type >= AIR_T_F1 && type <= AIR_T_F4)
      return 3 + type - AIR_T_F1;
   return 29 + type - AIR_T_I32;
}

/* the bitcode begins at a multiple of 16, and is one long */
#define AIR_ROUND16(n) (((n) + 15) & ~(size_t)15)

static int blob_reserve(air_blob *b, size_t bytes)
{
   uint8_t *p;
   if (bytes <= b->air_cap)
      return 0;
   p = (uint8_t*)realloc(b->air_data, bytes);
   if (!p)
      return -1;
   b->air_data = p;
   b->air_cap  = bytes;
   return 0;
}

void air_blob_free(air_blob *b)
{
   free(b->air_data);
   memset(b, 0, sizeof(*b));
}

int air_finish(air_module *m, air_blob *out)
{
   const int ios = AIR_IS_IOS(m->air_system), metal = metal_version(m);
   air_stream *s = &m->air_s;
   uint8_t *head, *p, *entry, *info, *bitcode, *hash;
   size_t head_bytes, entries, public_at, public_bytes, private_at, private_bytes, code_bytes;
   unsigned i, attributes = 0, names = 0;

   /* (what decides the version is among the arguments, all there before the
    * first call) */
   if (m->air_overflow || (metal >= 23 ? m->air_n_plain : m->air_n_pairs))
      return -1;
   write_metadata(m, 1);
   if (metal >= 20)
      for (i = 0; i < 3; i++)
         (void)air_i32(m, (int32_t)i); /* texture_access's */
   if (metal >= 23)
      (void)air_f32(m, 0); /* the least level */

   /* the head: at most this, whatever the function */
   for (i = 0; i < m->air_n_args; i++)
      attributes += m->air_args[i].air_kind == AIR_ARG_ATTRIBUTE;
   if (blob_reserve(out, 65536 + (size_t)m->air_n_words * 24 + (size_t)m->air_n_constants * 16))
      return -1;
   head = out->air_data;
   p = head + 88;
   p = put_le(p, 1, 4);                          /* one function */
   entry = p;
   p = put_tag(p + 4, "NAME", sizeof(AIR_FUNCTION_NAME));
   memcpy(p, AIR_FUNCTION_NAME, sizeof(AIR_FUNCTION_NAME));
   p += sizeof(AIR_FUNCTION_NAME);
   p = put_tag(p, "TYPE", 1);
   *p++ = m->air_stage == 5 ? 2 : m->air_stage == 4 ? 1 : 0;
   hash = p = put_tag(p, "HASH", 32);
   p = put_tag(p + 32, "MDSZ", 8);               /* the bitcode's size, below */
   p = put_tag(p + 8, "OFFT", 24);
   memset(p, 0, 24);
   p = put_tag(p + 24, "VERS", 8);
   p = put_le(p, metal >= 20 ? 2 : 1, 2);
   p = put_le(p, metal >= 20 ? (uint64_t)metal - 20 : 8, 2);
   p = put_le(p, (uint64_t)metal / 10, 2);
   p = put_le(p, (uint64_t)metal % 10, 2);
   memcpy(p, "ENDT", 4);
   p += 4;
   put_le(entry, (uint64_t)(p - entry), 4);
   entries   = (size_t)(p - entry);
   public_at = (size_t)(p - head);
   info = p;
   p += 4;
   if (attributes)
   {
      uint8_t *size;
      size = p + 4;
      p = put_tag(p, "VATT", 0);
      p = put_le(p, attributes, 2);
      for (i = 0; i < m->air_n_args; i++)
         if (m->air_args[i].air_kind == AIR_ARG_ATTRIBUTE)
         {
            char name[8];
            numbered(name, "in#", i);
            memcpy(p, name, strlen(name) + 1);
            p += strlen(name) + 1;
            p = put_le(p, m->air_args[i].air_where | 0x8000u, 2);
            names++;
         }
      put_le(size, (uint64_t)(p - size - 2), 2);
      p = put_tag(p, "VATY", 2 + names);
      p = put_le(p, names, 2);
      for (i = 0; i < m->air_n_args; i++)
         if (m->air_args[i].air_kind == AIR_ARG_ATTRIBUTE)
            *p++ = (uint8_t)data_type(m->air_args[i].air_type);
   }
   memcpy(p, "ENDT", 4);
   p += 4;
   put_le(info, (uint64_t)(p - info - 4), 4);
   public_bytes = (size_t)(p - info);
   private_at   = (size_t)(p - head);
   p = put_le(p, 4, 4);
   memcpy(p, "ENDT", 4);
   p += 4;
   head_bytes = AIR_ROUND16((size_t)(p - head));
   memset(p, 0, head_bytes - (size_t)(p - head));
   private_bytes = head_bytes - private_at;

   /* the bitcode, in the wrapper it has on Apple's systems */
   bitcode = head + head_bytes;
   memset(s, 0, sizeof(*s));
   s->air_at    = bitcode + 20;
   s->air_end   = out->air_data + out->air_cap - 16;
   s->air_width = 2;
   put_bits(s, 'B' | 'C' << 8 | 0xc0u << 16 | 0xdeu << 24, 32);
   enter_block(s, BLOCK_MODULE, 3);
   record1(s, MODULE_VERSION, 1);                /* operands by how far back they are */
   write_attributes(m);
   write_types(m);
   record_string(s, MODULE_TRIPLE, ios ? (metal == 20 ? "air64-apple-ios11.0.0" : "air64-apple-ios9.0.0")
         : metal == 23 ? "air64-apple-macosx11.0.0" : metal == 20 ? "air64-apple-macosx10.13.0" : "air64-apple-macosx10.11.0");
   record_string(s, MODULE_DATALAYOUT, "e-i64:64-v16:16-v24:32-v32:32-v48:64-v96:128-v192:256-v256:256-v512:512-v1024:1024-n8:16:32");
   write_functions(m);
   write_constants(m);
   write_metadata(m, 0);
   write_symbols(m);
   write_code(m);
   exit_block(s);
   if (s->air_overflow || m->air_overflow)
      return -1;
   put_le32(bitcode, 0x0b17c0deu);
   put_le32(bitcode + 4, 0);
   put_le32(bitcode + 8, 20);
   put_le32(bitcode + 12, (uint32_t)(s->air_at - bitcode) - 20);
   put_le32(bitcode + 16, 0xffffffffu);
   code_bytes = AIR_ROUND16((size_t)(s->air_at - bitcode));
   memset(s->air_at, 0, code_bytes - (size_t)(s->air_at - bitcode));
   sha256_of(bitcode, code_bytes, hash);
   put_le(hash + 32 + 6, code_bytes, 8);

   memcpy(head, "MTLB", 4);
   p = put_le(head + 4, ios ? 0x0001 : 0x8001, 2);
   p = put_le(p, 2, 2);
   p = put_le(p, 2, 2);
   memset(p, 0, 6);
   p = put_le(p + 6, head_bytes + code_bytes, 8);
   p = put_le(p, 88, 8);
   p = put_le(p, entries, 8);
   p = put_le(p, public_at, 8);
   p = put_le(p, public_bytes, 8);
   p = put_le(p, private_at, 8);
   p = put_le(p, private_bytes, 8);
   p = put_le(p, head_bytes, 8);
   put_le(p, code_bytes, 8);
   out->air_size = head_bytes + code_bytes;
   return 0;
}
