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
   DXIL_OP_DERIV_COARSE_Y = 84
};

/* LLVM's binary operators, casts and predicates, as bitcode numbers them */
enum
{
   DXIL_ADD = 0, DXIL_SUB = 1, DXIL_MUL = 2, DXIL_SDIV = 4, DXIL_SREM = 6, DXIL_ASHR = 9,
   DXIL_AND = 10, DXIL_OR = 11, DXIL_XOR = 12
};
/* Or'd into a float binary operator: not precise, as SPIR-V arithmetic
 * with no NoContraction is not (LLVM's unsafe-algebra flag, which readers
 * take for "fast"; none of the flags that assume no NaN or infinity) */
#define DXIL_FAST 0x100u
enum { DXIL_ZEXT = 1, DXIL_FPTOSI = 4, DXIL_SITOFP = 6, DXIL_BITCAST = 11 };
enum
{
   DXIL_FCMP_OEQ = 1, DXIL_FCMP_OGT = 2, DXIL_FCMP_OGE = 3, DXIL_FCMP_OLT = 4, DXIL_FCMP_OLE = 5,
   DXIL_FCMP_UNE = 14, DXIL_ICMP_EQ = 32, DXIL_ICMP_NE = 33, DXIL_ICMP_SGT = 38, DXIL_ICMP_SGE = 39,
   DXIL_ICMP_SLT = 40, DXIL_ICMP_SLE = 41
};

/* signature elements: semantic kinds, component types, interpolation */
enum { DXIL_SEM_ARBITRARY = 0, DXIL_SEM_POSITION = 3, DXIL_SEM_CLIP_DISTANCE = 6, DXIL_SEM_TARGET = 16, DXIL_SEM_DEPTH = 17 };
enum { DXIL_COMP_I32 = 4, DXIL_COMP_U32 = 5, DXIL_COMP_F32 = 9 };
enum { DXIL_INTERP_NONE = 0, DXIL_INTERP_CONSTANT = 1, DXIL_INTERP_LINEAR = 2, DXIL_INTERP_NOPERSPECTIVE = 4 };

/* resource classes, as dx.op.createHandle takes them */
enum { DXIL_CLASS_SRV = 0, DXIL_CLASS_UAV = 1, DXIL_CLASS_CBV = 2, DXIL_CLASS_SAMPLER = 3 };

size_t dxil_module_size(void);
/* stage: 0 a vertex shader, 4 a pixel shader (SPIR-V's numbers) */
void dxil_begin(dxil_module *m, int stage);

/* Each returns the id dx.op.createHandle takes as its range. */
unsigned dxil_srv(dxil_module *m, unsigned reg, int multisampled, int is_uint);
unsigned dxil_uav(dxil_module *m, unsigned reg);
unsigned dxil_cbv(dxil_module *m, unsigned reg, unsigned bytes);
unsigned dxil_sampler(dxil_module *m, unsigned reg);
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
void     dxil_br(dxil_module *m, unsigned block);
void     dxil_br_if(dxil_module *m, dxil_ref cond, unsigned block_true, unsigned block_false);
void     dxil_ret(dxil_module *m);

/* The container, in out (grown as needed, kept for reuse). 0 on success. */
int dxil_finish(dxil_module *m, dx_blob *out);

#ifdef __cplusplus
}
#endif

#endif
