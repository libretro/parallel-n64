#ifndef SPV_PARSE_H
#define SPV_PARSE_H

/* A SPIR-V module from vk_spirv.c, read back for the D3D translators
 * (spv_dxbc.c). C89.
 *
 * Only what vk_spirv.c writes is understood: one entry point, structured
 * selections and nothing else for control flow, locals as Function
 * variables, uniform and push blocks, combined image samplers and one R32F
 * storage image. Anything else makes spvp_parse fail, never a wrong shader.
 *
 * The tables are fixed in size and allocated once; a module that does not
 * fit is refused. */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SPVP_MAX_IDS     8192
#define SPVP_MAX_VARS    64
#define SPVP_MAX_MEMBERS 96

enum spvp_kind
{
   SPVP_NONE = 0,
   SPVP_TYPE_VOID, SPVP_TYPE_BOOL, SPVP_TYPE_INT, SPVP_TYPE_FLOAT, SPVP_TYPE_VECTOR,
   SPVP_TYPE_ARRAY, SPVP_TYPE_STRUCT, SPVP_TYPE_POINTER, SPVP_TYPE_FUNCTION,
   SPVP_TYPE_IMAGE, SPVP_TYPE_SAMPLED_IMAGE,
   SPVP_CONSTANT, SPVP_CONSTANT_COMPOSITE,
   SPVP_VARIABLE,
   SPVP_VALUE,          /* the result of an instruction in the function */
   SPVP_LABEL,
   SPVP_EXT_IMPORT
};

/* scalar classes */
enum { SPVP_FLOAT = 0, SPVP_SINT, SPVP_UINT, SPVP_BOOL };

/* storage classes, as SPIR-V numbers them */
enum
{
   SPVP_SC_UNIFORM_CONSTANT = 0, SPVP_SC_INPUT = 1, SPVP_SC_UNIFORM = 2, SPVP_SC_OUTPUT = 3,
   SPVP_SC_FUNCTION = 7, SPVP_SC_PUSH_CONSTANT = 9
};

/* built-ins, as SPIR-V numbers them */
enum
{
   SPVP_BI_POSITION = 0, SPVP_BI_CLIP_DISTANCE = 3, SPVP_BI_FRAG_COORD = 15, SPVP_BI_FRONT_FACING = 17,
   SPVP_BI_FRAG_DEPTH = 22
};

typedef struct spvp_id
{
   uint8_t  kind;
   uint8_t  scalar;      /* type: its scalar class; value: its type's */
   uint8_t  comps;       /* type: components of a vector (1 a scalar); value: its type's */
   uint8_t  flags;       /* SPVP_F_* */
   uint32_t type;        /* value, constant, variable: its type id */
   /* array: element type and length; pointer: pointee; image: sampled
    * type, multisampled, sampled (1 sampled, 2 storage); sampled image:
    * image type; constant: bits (composite: first constituent);
    * variable: storage class */
   uint32_t a, b, c;
   uint32_t first_word;  /* instruction: its first word in the module */
   uint32_t last_use;    /* value: the last instruction that reads it */
} spvp_id;

enum
{
   SPVP_F_BLOCK = 1, SPVP_F_FLAT = 2, SPVP_F_NOPERSPECTIVE = 4,
   SPVP_F_HAS_LOCATION = 8, SPVP_F_HAS_BUILTIN = 16, SPVP_F_HAS_BINDING = 32
};

typedef struct spvp_deco
{
   uint32_t location;
   uint32_t builtin;
   uint32_t set;
   uint32_t binding;
   uint32_t array_stride;
} spvp_deco;

typedef struct spvp_struct_info
{
   uint32_t id;
   unsigned count;
   uint32_t member_type[SPVP_MAX_MEMBERS];
   uint32_t offset[SPVP_MAX_MEMBERS];
} spvp_struct_info;

typedef struct spvp_module
{
   const uint32_t *w;
   unsigned        n;
   uint32_t        bound;
   int             stage;          /* 0 vertex, 4 fragment */
   uint32_t        entry;
   uint32_t        glsl;           /* GLSL.std.450 import */
   int             depth_replacing;
   int             interlock;
   unsigned        code_begin;     /* the function's first word */
   unsigned        code_end;
   unsigned        n_vars;
   unsigned        n_structs;
   int             refused_at;     /* the line that refused, for the tests */
   /* what is above is zero to begin with; of what is below, only the ids
    * the module has (most have a fraction of the room) */
   spvp_id         ids[SPVP_MAX_IDS];
   spvp_deco       deco[SPVP_MAX_IDS];
   uint32_t        vars[SPVP_MAX_VARS];
   spvp_struct_info structs[4];
} spvp_module;

/* 0 on success; the module is the words, which must stay valid. */
int spvp_parse(spvp_module *p, const uint32_t *words, unsigned count);

const spvp_struct_info *spvp_struct(const spvp_module *p, uint32_t id);

/* the type id a pointer variable points to */
uint32_t spvp_pointee(const spvp_module *p, uint32_t var);

/* bytes of a type in a block, std140 as vk_shaders lays it out */
uint32_t spvp_type_size(const spvp_module *p, uint32_t type);

#ifdef __cplusplus
}
#endif

#endif
