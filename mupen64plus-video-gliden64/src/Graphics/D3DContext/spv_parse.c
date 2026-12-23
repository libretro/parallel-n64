#include <stddef.h>
#include <string.h>

#include "spv_parse.h"

#define SPVP_REFUSE do { if (!p->refused_at) p->refused_at = __LINE__; return -1; } while (0)

/* the opcodes vk_spirv.c writes */
enum
{
   OP_EXTENSION = 10, OP_EXT_IMPORT = 11, OP_EXT_INST = 12, OP_MEMORY_MODEL = 14, OP_ENTRY_POINT = 15,
   OP_EXECUTION_MODE = 16, OP_CAPABILITY = 17, OP_TYPE_VOID = 19, OP_TYPE_BOOL = 20, OP_TYPE_INT = 21,
   OP_TYPE_FLOAT = 22, OP_TYPE_VECTOR = 23, OP_TYPE_IMAGE = 25, OP_TYPE_SAMPLED_IMAGE = 27,
   OP_TYPE_ARRAY = 28, OP_TYPE_STRUCT = 30, OP_TYPE_POINTER = 32, OP_TYPE_FUNCTION = 33,
   OP_CONSTANT = 43, OP_CONSTANT_COMPOSITE = 44, OP_FUNCTION = 54, OP_FUNCTION_END = 56,
   OP_VARIABLE = 59, OP_DECORATE = 71, OP_MEMBER_DECORATE = 72, OP_LABEL = 248
};

enum
{
   DEC_BLOCK = 2, DEC_ARRAY_STRIDE = 6, DEC_BUILTIN = 11, DEC_NOPERSPECTIVE = 13, DEC_FLAT = 14,
   DEC_LOCATION = 30, DEC_BINDING = 33, DEC_SET = 34, DEC_OFFSET = 35
};

enum { MODE_DEPTH_REPLACING = 12, MODE_PIXEL_INTERLOCK = 5366 };

static spvp_struct_info *struct_info(spvp_module *p, uint32_t id, int make)
{
   unsigned i;
   for (i = 0; i < p->n_structs; i++)
      if (p->structs[i].id == id)
         return &p->structs[i];
   if (!make || p->n_structs >= sizeof(p->structs) / sizeof(p->structs[0]))
      return NULL;
   memset(&p->structs[p->n_structs], 0, sizeof(p->structs[0]));
   p->structs[p->n_structs].id = id;
   return &p->structs[p->n_structs++];
}

const spvp_struct_info *spvp_struct(const spvp_module *p, uint32_t id)
{
   unsigned i;
   for (i = 0; i < p->n_structs; i++)
      if (p->structs[i].id == id)
         return &p->structs[i];
   return NULL;
}

uint32_t spvp_pointee(const spvp_module *p, uint32_t var)
{
   const spvp_id *v = &p->ids[var];
   if (v->kind != SPVP_VARIABLE || v->type >= p->bound)
      return 0;
   return p->ids[v->type].a;
}

uint32_t spvp_type_size(const spvp_module *p, uint32_t type)
{
   const spvp_id *t = &p->ids[type];
   switch (t->kind)
   {
      case SPVP_TYPE_BOOL: case SPVP_TYPE_INT: case SPVP_TYPE_FLOAT:
         return 4;
      case SPVP_TYPE_VECTOR:
         return 4u * t->comps;
      case SPVP_TYPE_ARRAY:
         return p->deco[type].array_stride * t->b;
      default:
         break;
   }
   return 0;
}

static int valid(const spvp_module *p, uint32_t id) { return id > 0 && id < p->bound; }

/* every id an instruction of the function reads, for last_use */
static void note_reads(spvp_module *p, unsigned at, unsigned op, unsigned len, unsigned index)
{
   const uint32_t *w = p->w + at;
   unsigned first, i;
   switch (op)
   {
      case OP_LABEL: case OP_FUNCTION: case OP_FUNCTION_END: case OP_VARIABLE:
         return;
      case 62:  /* OpStore: pointer, value */
      case 247: /* OpSelectionMerge */
      case 249: /* OpBranch */
      case 250: /* OpBranchConditional */
      case 99:  /* OpImageWrite */
         first = 1;
         break;
      case OP_EXT_INST:
         first = 5; /* result type, result, set, instruction */
         break;
      case 81:  /* OpCompositeExtract: composite, then literals */
         if (valid(p, w[3]) && w[3] < SPVP_MAX_IDS)
            p->ids[w[3]].last_use = index;
         return;
      case 79:  /* OpVectorShuffle: two vectors, then literals */
         if (valid(p, w[3])) p->ids[w[3]].last_use = index;
         if (valid(p, w[4])) p->ids[w[4]].last_use = index;
         return;
      case 88:  /* OpImageSampleExplicitLod: image, coord, mask, operands */
      case 95:  /* OpImageFetch */
         if (valid(p, w[3])) p->ids[w[3]].last_use = index;
         if (valid(p, w[4])) p->ids[w[4]].last_use = index;
         if (len > 6 && valid(p, w[6])) p->ids[w[6]].last_use = index;
         return;
      default:
         first = 3; /* result type, result */
         break;
   }
   for (i = first; i < len; i++)
      if (valid(p, w[i]))
         p->ids[w[i]].last_use = index;
}

int spvp_parse(spvp_module *p, const uint32_t *words, unsigned count)
{
   unsigned at, index;
   int in_function = 0;

   memset(p, 0, offsetof(spvp_module, ids));
   p->w = words;
   p->n = count;
   if (count < 5 || words[0] != 0x07230203u || words[3] > SPVP_MAX_IDS)
      SPVP_REFUSE;
   p->bound = words[3];
   memset(p->ids, 0, p->bound * sizeof(p->ids[0]));
   memset(p->deco, 0, p->bound * sizeof(p->deco[0]));

   for (at = 5, index = 0; at < count; index++)
   {
      unsigned len = words[at] >> 16;
      unsigned op  = words[at] & 0xffffu;
      const uint32_t *w = words + at;
      spvp_id *r;

      if (len == 0 || at + len > count)
         SPVP_REFUSE;

      switch (op)
      {
         case OP_EXTENSION: case OP_MEMORY_MODEL: case OP_CAPABILITY:
            break;
         case OP_EXT_IMPORT:
            if (!valid(p, w[1]))
               SPVP_REFUSE;
            p->ids[w[1]].kind = SPVP_EXT_IMPORT;
            p->glsl = w[1];
            break;
         case OP_ENTRY_POINT:
            p->stage = (int)w[1];
            p->entry = w[2];
            break;
         case OP_EXECUTION_MODE:
            if (w[2] == MODE_DEPTH_REPLACING)
               p->depth_replacing = 1;
            else if (w[2] == MODE_PIXEL_INTERLOCK)
               p->interlock = 1;
            break;
         case OP_DECORATE:
            if (!valid(p, w[1]))
               SPVP_REFUSE;
            switch (w[2])
            {
               case DEC_BLOCK:         p->ids[w[1]].flags |= SPVP_F_BLOCK; break;
               case DEC_FLAT:          p->ids[w[1]].flags |= SPVP_F_FLAT; break;
               case DEC_NOPERSPECTIVE: p->ids[w[1]].flags |= SPVP_F_NOPERSPECTIVE; break;
               case DEC_ARRAY_STRIDE:  p->deco[w[1]].array_stride = w[3]; break;
               case DEC_LOCATION:
                  p->deco[w[1]].location = w[3];
                  p->ids[w[1]].flags |= SPVP_F_HAS_LOCATION;
                  break;
               case DEC_BUILTIN:
                  p->deco[w[1]].builtin = w[3];
                  p->ids[w[1]].flags |= SPVP_F_HAS_BUILTIN;
                  break;
               case DEC_BINDING:
                  p->deco[w[1]].binding = w[3];
                  p->ids[w[1]].flags |= SPVP_F_HAS_BINDING;
                  break;
               case DEC_SET:
                  p->deco[w[1]].set = w[3];
                  break;
               default:
                  SPVP_REFUSE;
            }
            break;
         case OP_MEMBER_DECORATE:
         {
            spvp_struct_info *s;
            if (w[3] != DEC_OFFSET || w[2] >= SPVP_MAX_MEMBERS || !(s = struct_info(p, w[1], 1)))
               SPVP_REFUSE;
            s->offset[w[2]] = w[4];
            break;
         }
         case OP_TYPE_VOID: case OP_TYPE_BOOL: case OP_TYPE_INT: case OP_TYPE_FLOAT:
            if (!valid(p, w[1]))
               SPVP_REFUSE;
            r = &p->ids[w[1]];
            r->comps = 1;
            if (op == OP_TYPE_VOID)       { r->kind = SPVP_TYPE_VOID; }
            else if (op == OP_TYPE_BOOL)  { r->kind = SPVP_TYPE_BOOL;  r->scalar = SPVP_BOOL; }
            else if (op == OP_TYPE_FLOAT) { r->kind = SPVP_TYPE_FLOAT; r->scalar = SPVP_FLOAT; }
            else { r->kind = SPVP_TYPE_INT; r->scalar = w[3] ? SPVP_SINT : SPVP_UINT; }
            break;
         case OP_TYPE_VECTOR:
            if (!valid(p, w[1]) || !valid(p, w[2]) || w[3] < 2 || w[3] > 4)
               SPVP_REFUSE;
            r = &p->ids[w[1]];
            r->kind   = SPVP_TYPE_VECTOR;
            r->scalar = p->ids[w[2]].scalar;
            r->comps  = (uint8_t)w[3];
            r->a      = w[2];
            break;
         case OP_TYPE_ARRAY:
            if (!valid(p, w[1]) || !valid(p, w[2]) || !valid(p, w[3]) || p->ids[w[3]].kind != SPVP_CONSTANT)
               SPVP_REFUSE;
            r = &p->ids[w[1]];
            r->kind = SPVP_TYPE_ARRAY;
            r->a    = w[2];
            r->b    = p->ids[w[3]].a;
            break;
         case OP_TYPE_STRUCT:
         {
            spvp_struct_info *s;
            unsigned i;
            if (!valid(p, w[1]) || len - 2 > SPVP_MAX_MEMBERS || !(s = struct_info(p, w[1], 1)))
               SPVP_REFUSE;
            p->ids[w[1]].kind = SPVP_TYPE_STRUCT;
            s->count = len - 2;
            for (i = 0; i < s->count; i++)
               s->member_type[i] = w[2 + i];
            break;
         }
         case OP_TYPE_POINTER:
            if (!valid(p, w[1]) || !valid(p, w[3]))
               SPVP_REFUSE;
            r = &p->ids[w[1]];
            r->kind = SPVP_TYPE_POINTER;
            r->a    = w[3];
            r->b    = w[2];
            break;
         case OP_TYPE_FUNCTION:
            if (!valid(p, w[1]))
               SPVP_REFUSE;
            p->ids[w[1]].kind = SPVP_TYPE_FUNCTION;
            break;
         case OP_TYPE_IMAGE:
            if (!valid(p, w[1]) || !valid(p, w[2]) || w[3] != 1 || w[5] != 0)
               SPVP_REFUSE;
            r = &p->ids[w[1]];
            r->kind   = SPVP_TYPE_IMAGE;
            r->a      = w[2];
            r->b      = w[6];  /* multisampled */
            r->c      = w[7];  /* 1 sampled, 2 storage */
            r->scalar = p->ids[w[2]].scalar;
            break;
         case OP_TYPE_SAMPLED_IMAGE:
            if (!valid(p, w[1]) || !valid(p, w[2]))
               SPVP_REFUSE;
            r = &p->ids[w[1]];
            r->kind = SPVP_TYPE_SAMPLED_IMAGE;
            r->a    = w[2];
            break;
         case OP_CONSTANT:
            if (!valid(p, w[2]) || !valid(p, w[1]) || len != 4)
               SPVP_REFUSE;
            r = &p->ids[w[2]];
            r->kind   = SPVP_CONSTANT;
            r->type   = w[1];
            r->scalar = p->ids[w[1]].scalar;
            r->comps  = 1;
            r->a      = w[3];
            break;
         case OP_CONSTANT_COMPOSITE:
            if (!valid(p, w[2]) || !valid(p, w[1]) || len < 5 || len > 7)
               SPVP_REFUSE;
            r = &p->ids[w[2]];
            r->kind       = SPVP_CONSTANT_COMPOSITE;
            r->type       = w[1];
            r->scalar     = p->ids[w[1]].scalar;
            r->comps      = (uint8_t)(len - 3);
            r->first_word = at;
            break;
         case OP_VARIABLE:
            if (!valid(p, w[2]) || !valid(p, w[1]))
               SPVP_REFUSE;
            r = &p->ids[w[2]];
            r->kind = SPVP_VARIABLE;
            r->type = w[1];
            r->a    = w[3];
            {
               uint32_t pointee = p->ids[w[1]].a;
               r->scalar = p->ids[pointee].scalar;
               r->comps  = p->ids[pointee].comps;
            }
            if (w[3] != SPVP_SC_FUNCTION)
            {
               if (p->n_vars >= SPVP_MAX_VARS)
                  SPVP_REFUSE;
               p->vars[p->n_vars++] = w[2];
            }
            break;
         case OP_FUNCTION:
            if (in_function)
               SPVP_REFUSE;
            in_function   = 1;
            p->code_begin = at;
            break;
         case OP_FUNCTION_END:
            p->code_end = at;
            in_function = 0;
            break;
         case OP_LABEL:
            if (!valid(p, w[1]))
               SPVP_REFUSE;
            p->ids[w[1]].kind = SPVP_LABEL;
            break;
         default:
            if (!in_function)
               SPVP_REFUSE;
            /* an instruction with a result: types are known before the
             * function, so a result type is a type here */
            if (len >= 3 && valid(p, w[1]) && valid(p, w[2]) && p->ids[w[1]].kind >= SPVP_TYPE_VOID
                && p->ids[w[1]].kind <= SPVP_TYPE_SAMPLED_IMAGE
                && op != 62 && op != 247 && op != 250 && op != 99)
            {
               r = &p->ids[w[2]];
               r->kind       = SPVP_VALUE;
               r->type       = w[1];
               r->scalar     = p->ids[w[1]].scalar;
               r->comps      = p->ids[w[1]].comps ? p->ids[w[1]].comps : 1;
               r->first_word = at;
               r->last_use   = index;
            }
            break;
      }
      if (in_function)
         note_reads(p, at, op, len, index);
      at += len;
   }
   if (!p->code_begin || !p->code_end || p->interlock)
      SPVP_REFUSE;
   return 0;
}
