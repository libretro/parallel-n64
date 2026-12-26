#ifndef DXIL_WRITER_H
#define DXIL_WRITER_H

/* A D3D12 shader (DXIL, shader model 6.0) written directly: an LLVM 3.7
 * bitcode module of scalar instructions and dx.op calls, its metadata,
 * and the container around it (feature info, signatures, pipeline state
 * validation, digest), as the D3D12 runtime and Microsoft's validator
 * take what DirectXShaderCompiler writes for validator version 1.0. No
 * HLSL, no compiler. C89.
 *
 * The module is built in order: resources and signature elements, then
 * the one function's instructions, block after block, each ended by its
 * terminator; blocks are numbered as they come. A value is a dxil_ref.
 * Everything is held in fixed tables in one allocation made once
 * (dxil_module_size); what does not fit makes dxil_finish fail. */

#include <stddef.h>
#include <stdint.h>

#include "dx_shader.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t dxil_ref;
typedef struct dxil_module dxil_module;

/* types */
enum
{
   DXIL_T_VOID = 0, DXIL_T_FLOAT, DXIL_T_I32, DXIL_T_I1, DXIL_T_I8, DXIL_T_I64, DXIL_T_I8P,
   DXIL_T_HANDLE, DXIL_T_RESRET_F, DXIL_T_RESRET_I, DXIL_T_CBRET_F, DXIL_T_CBRET_I, DXIL_T_DIMS,
   DXIL_T_FLOATP, DXIL_T_I32P, DXIL_T_HANDLEP, DXIL_T_MAIN, DXIL_T_MAINP,
   DXIL_T_I32_SHARED, /* a pointer to an i32 the thread group shares (address space 3) */
   DXIL_T_FIXED
};

/* the functions a module can call: dx.op.*, by overload */
enum
{
   DXIL_FN_MAIN = 0,
   DXIL_FN_CREATE_HANDLE, DXIL_FN_LOAD_INPUT_F, DXIL_FN_LOAD_INPUT_I, DXIL_FN_STORE_OUTPUT_F,
   DXIL_FN_STORE_OUTPUT_I, DXIL_FN_CBUFFER_F, DXIL_FN_CBUFFER_I, DXIL_FN_SAMPLE, DXIL_FN_SAMPLE_LEVEL,
   DXIL_FN_TEXTURE_LOAD_F, DXIL_FN_TEXTURE_LOAD_I, DXIL_FN_GET_DIMENSIONS, DXIL_FN_TEXTURE_STORE_F,
   DXIL_FN_UNARY_F, DXIL_FN_BINARY_F, DXIL_FN_DOT2, DXIL_FN_DOT3, DXIL_FN_DOT4, DXIL_FN_DISCARD,
   /* what a compute shader adds */
   DXIL_FN_THREAD_ID, DXIL_FN_GROUP_ID, DXIL_FN_THREAD_ID_IN_GROUP, DXIL_FN_FLAT_THREAD_ID_IN_GROUP,
   DXIL_FN_BUFFER_LOAD_I, DXIL_FN_BUFFER_STORE_I, DXIL_FN_TEXTURE_STORE_I, DXIL_FN_ATOMIC_BINOP,
   DXIL_FN_ATOMIC_CMPXCHG, DXIL_FN_BARRIER, DXIL_FN_UNARY_I, DXIL_FN_UNARY_BITS, DXIL_FN_BINARY_I,
   DXIL_FN_TERTIARY_I,
   DXIL_FN_COUNT
};

/* dx.op opcodes, the first argument of each call */
enum
{
   DXIL_OP_LOAD_INPUT = 4, DXIL_OP_STORE_OUTPUT = 5, DXIL_OP_FABS = 6, DXIL_OP_SIN = 13,
   DXIL_OP_EXP = 21, DXIL_OP_FRC = 22, DXIL_OP_LOG = 23, DXIL_OP_ROUND_NI = 27,
   DXIL_OP_FMAX = 35, DXIL_OP_FMIN = 36, DXIL_OP_DOT2 = 54, DXIL_OP_DOT3 = 55, DXIL_OP_DOT4 = 56,
   DXIL_OP_CREATE_HANDLE = 57, DXIL_OP_CBUFFER_LOAD_LEGACY = 59, DXIL_OP_SAMPLE = 60,
   DXIL_OP_SAMPLE_LEVEL = 62, DXIL_OP_TEXTURE_LOAD = 66, DXIL_OP_TEXTURE_STORE = 67,
   DXIL_OP_GET_DIMENSIONS = 72, DXIL_OP_DISCARD = 82, DXIL_OP_DERIV_COARSE_X = 83,
   DXIL_OP_DERIV_COARSE_Y = 84,
   DXIL_OP_BFREV = 30, DXIL_OP_COUNT_BITS = 31, DXIL_OP_FIRST_BIT_LO = 32, DXIL_OP_FIRST_BIT_HI = 33,
   DXIL_OP_FIRST_BIT_SHI = 34, DXIL_OP_IMAX = 37, DXIL_OP_IMIN = 38, DXIL_OP_UMAX = 39, DXIL_OP_UMIN = 40,
   DXIL_OP_IMAD = 48, DXIL_OP_UMAD = 49, DXIL_OP_IBFE = 51, DXIL_OP_UBFE = 52, DXIL_OP_BFI = 53,
   DXIL_OP_BUFFER_LOAD = 68, DXIL_OP_BUFFER_STORE = 69, DXIL_OP_ATOMIC_BINOP = 78,
   DXIL_OP_ATOMIC_CMPXCHG = 79, DXIL_OP_BARRIER = 80, DXIL_OP_THREAD_ID = 93, DXIL_OP_GROUP_ID = 94,
   DXIL_OP_THREAD_ID_IN_GROUP = 95, DXIL_OP_FLAT_THREAD_ID_IN_GROUP = 96
};

/* dx.op.atomicBinOp's operations, and dx.op.barrier's modes (or'd) */
enum
{
   DXIL_ATOMIC_ADD = 0, DXIL_ATOMIC_AND, DXIL_ATOMIC_OR, DXIL_ATOMIC_XOR, DXIL_ATOMIC_IMIN,
   DXIL_ATOMIC_IMAX, DXIL_ATOMIC_UMIN, DXIL_ATOMIC_UMAX, DXIL_ATOMIC_EXCHANGE
};
enum { DXIL_BARRIER_SYNC_GROUP = 1, DXIL_BARRIER_UAV_GLOBAL = 2, DXIL_BARRIER_UAV_GROUP = 4, DXIL_BARRIER_SHARED = 8 };

/* LLVM's binary operators, casts and predicates, as bitcode numbers them */
enum
{
   DXIL_ADD = 0, DXIL_SUB = 1, DXIL_MUL = 2, DXIL_UDIV = 3, DXIL_SDIV = 4, DXIL_UREM = 5, DXIL_SREM = 6,
   DXIL_SHL = 7, DXIL_LSHR = 8, DXIL_ASHR = 9, DXIL_AND = 10, DXIL_OR = 11, DXIL_XOR = 12
};
/* Or'd into a float binary operator: not precise, as SPIR-V arithmetic
 * with no NoContraction is not (LLVM's unsafe-algebra flag, which readers
 * take for "fast"; none of the flags that assume no NaN or infinity) */
#define DXIL_FAST 0x100u
enum
{
   DXIL_TRUNC = 0, DXIL_ZEXT = 1, DXIL_SEXT = 2, DXIL_FPTOUI = 3, DXIL_FPTOSI = 4, DXIL_UITOFP = 5,
   DXIL_SITOFP = 6, DXIL_BITCAST = 11
};
enum
{
   DXIL_FCMP_OEQ = 1, DXIL_FCMP_OGT = 2, DXIL_FCMP_OGE = 3, DXIL_FCMP_OLT = 4, DXIL_FCMP_OLE = 5,
   DXIL_FCMP_UNE = 14, DXIL_ICMP_EQ = 32, DXIL_ICMP_NE = 33, DXIL_ICMP_UGT = 34, DXIL_ICMP_UGE = 35,
   DXIL_ICMP_ULT = 36, DXIL_ICMP_ULE = 37, DXIL_ICMP_SGT = 38, DXIL_ICMP_SGE = 39,
   DXIL_ICMP_SLT = 40, DXIL_ICMP_SLE = 41
};

/* signature elements: semantic kinds, component types, interpolation */
enum { DXIL_SEM_ARBITRARY = 0, DXIL_SEM_VERTEX_ID = 1, DXIL_SEM_POSITION = 3, DXIL_SEM_CLIP_DISTANCE = 6, DXIL_SEM_FRONT_FACE = 13,
   DXIL_SEM_TARGET = 16, DXIL_SEM_DEPTH = 17 };
enum { DXIL_COMP_I32 = 4, DXIL_COMP_U32 = 5, DXIL_COMP_F32 = 9 };
enum { DXIL_INTERP_NONE = 0, DXIL_INTERP_CONSTANT = 1, DXIL_INTERP_LINEAR = 2, DXIL_INTERP_NOPERSPECTIVE = 4 };

/* resource classes, as dx.op.createHandle takes them */
enum { DXIL_CLASS_SRV = 0, DXIL_CLASS_UAV = 1, DXIL_CLASS_CBV = 2, DXIL_CLASS_SAMPLER = 3 };

size_t dxil_module_size(void);
/* stage: 0 a vertex shader, 4 a pixel shader, 5 a compute shader
 * (SPIR-V's numbers) */
void dxil_begin(dxil_module *m, int stage);
/* a compute shader's thread group: required of one */
void dxil_thread_group(dxil_module *m, unsigned x, unsigned y, unsigned z);

/* Each returns the id dx.op.createHandle takes as its range. */
unsigned dxil_srv(dxil_module *m, unsigned reg, int multisampled, int is_uint);
unsigned dxil_uav(dxil_module *m, unsigned reg);
unsigned dxil_cbv(dxil_module *m, unsigned reg, unsigned bytes);
unsigned dxil_sampler(dxil_module *m, unsigned reg);
/* A buffer of bytes read (and, a UAV, written) by offset: what a storage
 * buffer is here. dx.op.bufferLoad and bufferStore take its handle. */
unsigned dxil_srv_raw(dxil_module *m, unsigned reg);
unsigned dxil_uav_raw(dxil_module *m, unsigned reg);
/* Any resource, in a register space: @shape 2 a 2D texture, 3 a
 * multisampled one, 7 an array of 2D ones, 10 a typed buffer, 11 a raw
 * one (no @comp_type);
 * @bytes a cbuffer's size. */
unsigned dxil_resource_add(dxil_module *m, unsigned resource_class, unsigned space, unsigned reg,
      unsigned shape, unsigned comp_type, unsigned bytes);
/* the module reads a typed UAV */
void dxil_uses_uav_load(dxil_module *m);

/* A signature element of one row; row -1: none (SV_Depth). Returns the id
 * dx.op.loadInput and storeOutput take. */
unsigned dxil_signature(dxil_module *m, int output, const char *name, unsigned index,
      unsigned semantic, unsigned comp_type, unsigned interpolation, unsigned cols, int row);

/* constants */
dxil_ref dxil_i32(dxil_module *m, int32_t v);
dxil_ref dxil_i8(dxil_module *m, int v);
dxil_ref dxil_i1(dxil_module *m, int v);
dxil_ref dxil_f32(dxil_module *m, uint32_t bits);
dxil_ref dxil_undef(dxil_module *m, unsigned type);

/* [length x float] or [length x i32]; its pointer type is the next id */
unsigned dxil_array_type(dxil_module *m, unsigned element, unsigned length);

/* instructions */
dxil_ref dxil_binop(dxil_module *m, unsigned op, dxil_ref a, dxil_ref b);
dxil_ref dxil_cast(dxil_module *m, unsigned op, dxil_ref a, unsigned type);
dxil_ref dxil_cmp(dxil_module *m, unsigned predicate, dxil_ref a, dxil_ref b);
dxil_ref dxil_select(dxil_module *m, dxil_ref cond, dxil_ref a, dxil_ref b);
dxil_ref dxil_extract(dxil_module *m, dxil_ref aggregate, unsigned index);
dxil_ref dxil_alloca(dxil_module *m, unsigned type);
dxil_ref dxil_load(dxil_module *m, dxil_ref pointer, unsigned type);
void     dxil_store(dxil_module *m, dxil_ref pointer, dxil_ref value);
/* &array[index] */
dxil_ref dxil_element(dxil_module *m, unsigned array_type, dxil_ref pointer, dxil_ref index);
/* a call's value; 0 for a function returning nothing */
dxil_ref dxil_call(dxil_module *m, unsigned fn, const dxil_ref *args, unsigned count);
/* An i32 the threads of a compute shader's group share, zero at first:
 * what dxil_load, dxil_store and dxil_atomic take as their pointer. At
 * most DXIL_MAX_SHARED of them. */
#define DXIL_MAX_SHARED 8
dxil_ref dxil_shared_i32(dxil_module *m);
/* *pointer = *pointer @operation value, at once; what it held. The
 * operations as LLVM numbers them. */
enum { DXIL_RMW_XCHG = 0, DXIL_RMW_ADD = 1, DXIL_RMW_AND = 3, DXIL_RMW_OR = 5, DXIL_RMW_XOR = 6 };
dxil_ref dxil_atomic(dxil_module *m, unsigned operation, dxil_ref pointer, dxil_ref value);
/* A value that is one of @count others by the block control came from.
 * Its place among the block's instructions is first, before any that is
 * no phi. Each incoming value is named after, with dxil_phi_from, once it
 * exists: it may be a later instruction's (a loop's). @at: what
 * dxil_phi_from takes. */
dxil_ref dxil_phi(dxil_module *m, unsigned type, unsigned count, uint32_t *at);
void     dxil_phi_from(dxil_module *m, uint32_t at, unsigned index, dxil_ref value, unsigned block);
/* To one of @count blocks by @value (i32), else to @block_default. Each
 * case is named after, with dxil_switch_case. */
void     dxil_switch(dxil_module *m, dxil_ref value, unsigned block_default, unsigned count, uint32_t *at);
void     dxil_switch_case(dxil_module *m, uint32_t at, unsigned index, int32_t value, unsigned block);
void     dxil_unreachable(dxil_module *m);
void     dxil_br(dxil_module *m, unsigned block);
void     dxil_br_if(dxil_module *m, dxil_ref cond, unsigned block_true, unsigned block_false);
void     dxil_ret(dxil_module *m);

/* The container, in out (grown as needed, kept for reuse). 0 on success. */
int dxil_finish(dxil_module *m, dx_blob *out);

#ifdef __cplusplus
}
#endif

#endif
