#ifndef AIR_WRITER_H
#define AIR_WRITER_H

/* A Metal library with one vertex, fragment or kernel function, written directly:
 * the function as AIR (Apple Intermediate Representation), which is LLVM
 * bitcode with functions and metadata of Apple's, in the .metallib
 * container Metal loads. No Metal source, no compiler. C89.
 *
 * It is the AIR of Metal 1.1, for macOS 10.11, iOS 9 and tvOS 9 and later
 * (a system takes the AIR of every one before it), and the bitcode of LLVM
 * 3.5, which those systems read and the later ones still do. On macOS a
 * function that reads what its pixel has (air_color) is of Metal 2.3, for
 * macOS 11, the first where that can be asked of a Mac. One with atomics is
 * of Metal 2.0 where the system has that (AIR_MACOS_10_13, AIR_IOS_11):
 * Apple's compiler of today ends on those of Metal 1.1's AIR.
 *
 * The function is built in order: its arguments and results, then its
 * instructions, block after block, each block ended by its terminator;
 * blocks are numbered as they come. A value is an air_ref, and a scalar
 * but where said. Everything is held in fixed tables in one allocation
 * made once (air_module_size); what does not fit makes air_finish fail. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t air_ref;
typedef struct air_module air_module;

/* no value: never one a call here returns */
#define AIR_NONE 0xffffffffu

typedef struct air_blob
{
   uint8_t *air_data;
   size_t   air_size;
   size_t   air_cap;
} air_blob;

/* The first systems the AIR is for, whatever is in it, and those that have
 * Metal 2.0. tvOS takes iOS's. */
enum { AIR_MACOS = 0, AIR_IOS = 1, AIR_MACOS_10_13 = 2, AIR_IOS_11 = 3 };
#define AIR_IS_IOS(system) ((system) & 1)

/* types */
enum
{
   AIR_T_VOID = 0, AIR_T_F1, AIR_T_F2, AIR_T_F3, AIR_T_F4, AIR_T_I32, AIR_T_I2, AIR_T_I3, AIR_T_I4, AIR_T_I1,
   AIR_T_ROW_PTR,          /* to a buffer's rows of four floats */
   AIR_T_TEX_STRUCT, AIR_T_TEX, AIR_T_TEX_MS_STRUCT, AIR_T_TEX_MS, AIR_T_SAMPLER_STRUCT, AIR_T_SAMPLER,
   AIR_T_CLIP,             /* an array of one float */
   AIR_T_SDK,              /* and of two ints */
   AIR_T_METADATA,
   AIR_T_FIXED,
   /* only in a function that takes words, atomics or an array of textures */
   AIR_T_WORDS_DEVICE = 0xf0, AIR_T_WORDS_CONSTANT, AIR_T_WORDS_SHARED, AIR_T_TEX_ARRAY_STRUCT, AIR_T_TEX_ARRAY
};

/* Metal's functions, those the shaders call */
enum
{
   AIR_FN_MAIN = 0,
   AIR_FN_FLOOR, AIR_FN_FMIN, AIR_FN_FMAX, AIR_FN_LOG2, AIR_FN_POW, AIR_FN_SIN, AIR_FN_DFDX, AIR_FN_DFDY,
   AIR_FN_SAMPLE, AIR_FN_READ, AIR_FN_READ_UINT, AIR_FN_READ_MS, AIR_FN_WIDTH, AIR_FN_HEIGHT,
   AIR_FN_WIDTH_MS, AIR_FN_HEIGHT_MS, AIR_FN_DISCARD,
   AIR_FN_F32_OF_S32, AIR_FN_F32_OF_U32, AIR_FN_S32_OF_F32, AIR_FN_U32_OF_F32,   /* (air_convert) */
   AIR_FN_BASE_COUNT,
   /* these, each with its arguments: (x, false) for CLZ and CTZ; (array,
    * where, layer, level); (texture, where, four values, level) for WRITE;
    * the atomics are air_atomic's and BARRIER air_barrier's */
   AIR_FN_FABS = AIR_FN_BASE_COUNT, AIR_FN_CLZ, AIR_FN_CTZ, AIR_FN_POPCOUNT, AIR_FN_READ_ARRAY_UINT, AIR_FN_READ_ARRAY,
   AIR_FN_WRITE_UINT, AIR_FN_WRITE,
   AIR_FN_ATOMIC_ADD, AIR_FN_ATOMIC_AND, AIR_FN_ATOMIC_OR, AIR_FN_ATOMIC_XOR, AIR_FN_ATOMIC_XCHG,
   AIR_FN_SHARED_ADD, AIR_FN_SHARED_AND, AIR_FN_SHARED_OR, AIR_FN_SHARED_XOR, AIR_FN_SHARED_XCHG,
   AIR_FN_BARRIER,
   AIR_FN_COUNT
};

/* LLVM's binary operators, casts and predicates, as bitcode numbers them.
 * (Its casts between floats and integers are not among them: Apple's
 * compiler never writes one, but calls a function of Metal's.) */
enum
{
   AIR_ADD = 0, AIR_SUB = 1, AIR_MUL = 2, AIR_UDIV = 3, AIR_SDIV = 4, AIR_UREM = 5, AIR_SREM = 6,
   AIR_SHL = 7, AIR_LSHR = 8, AIR_ASHR = 9, AIR_AND = 10, AIR_OR = 11, AIR_XOR = 12
};
enum { AIR_TRUNC = 0, AIR_ZEXT = 1, AIR_SEXT = 2, AIR_BITCAST = 11 };
enum
{
   AIR_FCMP_OEQ = 1, AIR_FCMP_OGT = 2, AIR_FCMP_OGE = 3, AIR_FCMP_OLT = 4, AIR_FCMP_OLE = 5,
   AIR_FCMP_UNE = 14, AIR_ICMP_EQ = 32, AIR_ICMP_NE = 33, AIR_ICMP_UGT = 34, AIR_ICMP_UGE = 35,
   AIR_ICMP_ULT = 36, AIR_ICMP_ULE = 37, AIR_ICMP_SGT = 38, AIR_ICMP_SGE = 39,
   AIR_ICMP_SLT = 40, AIR_ICMP_SLE = 41
};

/* what a value from one stage to the next is */
enum { AIR_SMOOTH = 0, AIR_LINEAR /* on the screen */, AIR_FLAT };

size_t air_module_size(void);
/* @stage: 0 a vertex function, 4 a fragment function, 5 a kernel (SPIR-V's
 * numbers) */
void air_begin(air_module *m, int stage, int system);

/* The arguments, in this order: what comes from the vertex or the stage
 * before, colours, buffers, textures, samplers. Each is the argument's value: a
 * vector where @type is one. */
air_ref air_attribute(air_module *m, unsigned type, unsigned location);
air_ref air_varying(air_module *m, unsigned type, unsigned location, int interpolation);
air_ref air_frag_coord(air_module *m);
/* What the pixel has in colour attachment @index, four floats: all that was
 * drawn there before, in order. Apple's GPUs have it. */
air_ref air_color(air_module *m, unsigned index);
/* a constant buffer: a pointer to its rows of 16 bytes */
air_ref air_buffer(air_module *m, unsigned index);
air_ref air_texture(air_module *m, unsigned index, int multisampled, int is_uint);
air_ref air_sampler(air_module *m, unsigned index);
/* Which vertex this is, from 0: an int. */
air_ref air_vertex_id(air_module *m);
/* What a kernel is told of its thread; three ints, but the last one int */
enum { AIR_THREAD_IN_GRID = 0, AIR_THREADGROUP_IN_GRID, AIR_THREAD_IN_THREADGROUP, AIR_THREAD_INDEX_IN_THREADGROUP };
air_ref air_thread(air_module *m, int what);
/* a buffer of 32-bit words: a constant one, or one of the device's */
enum { AIR_WORDS_CONSTANT = 0, AIR_WORDS_READ, AIR_WORDS_READ_WRITE };
air_ref air_words(air_module *m, unsigned index, int access);
air_ref air_texture_array(air_module *m, unsigned index, int is_uint);
/* a texture that is only written */
air_ref air_texture_written(air_module *m, unsigned index, int is_uint);

/* The results, in this order: a vertex function's position, what it hands
 * on and its clip distance; a fragment function's colours and its depth.
 * Each returns its place in air_ret's list. */
unsigned air_out_position(air_module *m);
unsigned air_out_varying(air_module *m, unsigned type, unsigned location);
unsigned air_out_clip_distance(air_module *m);
unsigned air_out_color(air_module *m, unsigned type, unsigned index);
unsigned air_out_depth(air_module *m);
/* four unsigned ints */
unsigned air_out_color_uint(air_module *m, unsigned index);

/* constants */
air_ref air_i32(air_module *m, int32_t v);
air_ref air_i1(air_module *m, int v);
air_ref air_f32(air_module *m, uint32_t bits);
air_ref air_undef(air_module *m, unsigned type);
air_ref air_zero(air_module *m, unsigned type);

/* [length x element], for a local array; its pointer is the next type */
unsigned air_array_type(air_module *m, unsigned element, unsigned length);

/* instructions */
air_ref air_binop(air_module *m, unsigned op, air_ref a, air_ref b);
air_ref air_cast(air_module *m, unsigned op, air_ref a, unsigned type);
/* A float of an integer, or an integer of a float: @fn is AIR_FN_F32_OF_S32
 * to AIR_FN_U32_OF_F32. A constant is converted here. */
air_ref air_convert(air_module *m, unsigned fn, air_ref a);
air_ref air_cmp(air_module *m, unsigned predicate, air_ref a, air_ref b);
air_ref air_select(air_module *m, air_ref cond, air_ref a, air_ref b);
/* one scalar of a vector, and a vector with one of its scalars another */
air_ref air_extract(air_module *m, air_ref vector, unsigned index);
air_ref air_insert(air_module *m, air_ref vector, air_ref scalar, unsigned index);
air_ref air_alloca(air_module *m, unsigned array_type);
/* &array[index] of a local array */
air_ref air_element(air_module *m, air_ref array, air_ref index);
/* (@align: what the pointer is a multiple of, 4, 8 or 16) */
air_ref air_load(air_module *m, air_ref pointer, unsigned align);
void    air_store(air_module *m, air_ref pointer, air_ref value, unsigned align);
/* a buffer's row, loaded: a vector of four floats */
air_ref air_row(air_module *m, air_ref buffer, air_ref index);
/* &words[index] of a buffer of words */
air_ref air_word(air_module *m, air_ref words, air_ref index);
/* a word of the memory a threadgroup shares: its pointer */
air_ref air_shared_word(air_module *m);
/* What the word at @pointer was before @fn (AIR_FN_ATOMIC_*, or
 * AIR_FN_SHARED_* for a shared word) made it another with @value. Relaxed. */
air_ref air_atomic(air_module *m, unsigned fn, air_ref pointer, air_ref value);
/* The threadgroup meets here, and what its threads wrote before is seen
 * after: AIR_MEM_* or'ed */
enum { AIR_MEM_DEVICE = 1, AIR_MEM_SHARED = 2, AIR_MEM_TEXTURE = 4 };
void    air_barrier(air_module *m, int memory);
/* a call's value; AIR_NONE for a function returning nothing */
air_ref air_call(air_module *m, unsigned fn, const air_ref *args, unsigned count);
/* One of two values by the block control came from: first in its block */
air_ref air_phi(air_module *m, unsigned type, air_ref a, unsigned block_a, air_ref b, unsigned block_b);
/* One of @count values by the block control came from, said once they all
 * are there: air_phi_from(m, *@list, 0 to @count - 1, value, block) */
air_ref air_phi_list(air_module *m, unsigned type, unsigned count, uint32_t *list);
void    air_phi_from(air_module *m, uint32_t list, unsigned at, air_ref value, unsigned block);
void    air_br(air_module *m, unsigned block);
/* and to one of @count blocks by an int's value, each then said with
 * air_switch_case(m, *@list, 0 to @count - 1, value, block) */
void    air_switch(air_module *m, air_ref value, unsigned block_default, unsigned count, uint32_t *list);
void    air_switch_case(air_module *m, uint32_t list, unsigned at, int32_t value, unsigned block);
void    air_unreachable(air_module *m);
void    air_br_if(air_module *m, air_ref cond, unsigned block_true, unsigned block_false);
/* The results: vectors where they are, a clip distance the scalar. A
 * kernel has none. */
void    air_ret(air_module *m, const air_ref *results);

/* The library; 0 on success. @out is grown where it is too small. The
 * function in it is AIR_FUNCTION_NAME. */
#define AIR_FUNCTION_NAME "main0"
int  air_finish(air_module *m, air_blob *out);
void air_blob_free(air_blob *b);

#ifdef __cplusplus
}
#endif

#endif
