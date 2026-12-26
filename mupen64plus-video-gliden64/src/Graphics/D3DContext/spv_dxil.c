/* vk_spirv.c's SPIR-V as a D3D12 shader (DXIL, shader model 6.0),
 * through dxil_writer.c. C89.
 *
 * DXIL has no vectors: each SPIR-V value is up to four scalar values, and
 * an extract, a shuffle or a spread only names other ones. Locals and
 * outputs are stack slots (SPIR-V's code has no phi), one per component,
 * local arrays one array per component; the outputs are stored to the
 * signature at each return. A SPIR-V block is a DXIL block, in the same
 * order. Resources' handles are made at the top; a cbuffer row or an input
 * loaded twice in one block is loaded once.
 *
 * The signatures' rows are spv_dxbc.c's registers, so the D3D12 renderer
 * lays its vertex inputs out as the D3D11 one does. */

#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#include "dx_shader.h"
#include "spv_parse.h"
#include "dxil_writer.h"

#define DXL_ROW_CACHE   64
#define DXL_INPUT_CACHE 32

enum { DXL_NONE = 0, DXL_VALUE, DXL_IMAGE };

typedef struct dxl_val
{
   dxil_ref r[4];
   uint8_t  n;
   uint8_t  kind;
   uint8_t  binding;   /* DXL_IMAGE */
} dxl_val;

typedef struct dxl_ptr
{
   uint32_t var;
   uint32_t idx[2];
   uint8_t  count;
} dxl_ptr;

typedef struct dxl_ctx
{
   const dx_bindings *b;
   int                refused_at;   /* the line that refused, for the tests */
   int                failed;
   int                dead;         /* after a kill, until the next label */
   int                started;      /* the first block's top is written */
   /* resources: what the code uses, then their handles */
   uint32_t           srv_used, srv_uint, srv_ms, sampler_used, uav_used, cb_used;
   uint16_t           cb_rows[32];
   dxil_ref           srv[DX_MAX_BINDINGS], sampler[DX_MAX_BINDINGS], uav[DX_MAX_BINDINGS], cb[32];
   /* loaded in this block */
   struct { uint8_t cb, is_int; dxil_ref row, value; } rows[DXL_ROW_CACHE];
   unsigned           n_rows;
   struct { uint32_t var; uint8_t comp; dxil_ref value; } inputs[DXL_INPUT_CACHE];
   unsigned           n_inputs;
   /* what is above is zeroed, and by what the module has of them the
    * arrays by id */
   spvp_module        p;
   dxl_val            val[SPVP_MAX_IDS];
   dxl_ptr            ptr[SPVP_MAX_IDS];
   dxil_ref           var_slot[SPVP_MAX_IDS][4];
   uint16_t           var_array[SPVP_MAX_IDS];   /* a local array's type */
   uint16_t           block_of[SPVP_MAX_IDS];    /* a label's block */
   uint16_t           loaded_var[SPVP_MAX_IDS];  /* the image variable a value was loaded from */
   uint8_t            sig_id[SPVP_MAX_IDS];
} dxl_ctx;

/* the module follows the context in the scratch memory */
#define DXL_MODULE(c) ((dxil_module*)(void*)((uint8_t*)(c) + ((sizeof(dxl_ctx) + 15) & ~(size_t)15)))

size_t dxil_scratch_size(void)
{
   return ((sizeof(dxl_ctx) + 15) & ~(size_t)15) + dxil_module_size();
}

int dxil_refused_at(const void *scratch)
{
   const dxl_ctx *c = (const dxl_ctx*)scratch;
   return c->refused_at ? c->refused_at : -c->p.refused_at;
}

#define DXL_FAIL(c) do { (c)->failed = 1; if (!(c)->refused_at) (c)->refused_at = __LINE__; } while (0)

static unsigned storage(const dxl_ctx *c, uint32_t var) { return c->p.ids[var].a; }

static int builtin(const dxl_ctx *c, uint32_t var)
{
   return (c->p.ids[var].flags & SPVP_F_HAS_BUILTIN) ? (int)c->p.deco[var].builtin : -1;
}

/* rows, as spv_dxbc.c gives registers: the position first, then locations */
static unsigned io_row(const dxl_ctx *c, uint32_t var)
{
   if (builtin(c, var) == SPVP_BI_POSITION || builtin(c, var) == SPVP_BI_FRAG_COORD)
      return 0;
   if (c->p.stage == 0 && storage(c, var) == SPVP_SC_INPUT)
      return c->p.deco[var].location;
   if (c->p.stage == 4 && storage(c, var) == SPVP_SC_OUTPUT)
      return c->p.deco[var].location;
   return 1 + c->p.deco[var].location;
}

/* the row after those of class @sc's locations: the clip distances' out of
 * a vertex shader, the facing's into a pixel shader */
static unsigned next_row(const dxl_ctx *c, unsigned sc)
{
   unsigned i, top = 0;
   for (i = 0; i < c->p.n_vars; i++)
   {
      uint32_t v = c->p.vars[i];
      if (storage(c, v) == sc && (c->p.ids[v].flags & SPVP_F_HAS_LOCATION)
          && 2 + c->p.deco[v].location > top)
         top = 2 + c->p.deco[v].location;
   }
   return top ? top : 1;
}

/* how many clip distances the variable @v has: one or two */
static unsigned clip_count(const dxl_ctx *c, uint32_t v)
{
   const unsigned n = c->p.ids[c->p.ids[c->p.ids[v].type].a].b;
   return n == 2 ? 2 : 1;
}

static unsigned scalar_type(const dxl_ctx *c, uint32_t id)
{
   switch (c->p.ids[id].scalar)
   {
      case SPVP_FLOAT: return DXIL_T_FLOAT;
      case SPVP_BOOL:  return DXIL_T_I1;
      default: break;
   }
   return DXIL_T_I32;
}

/* ---- values ---- */

static const dxl_val *get(dxl_ctx *c, uint32_t id)
{
   const spvp_id *s = &c->p.ids[id];
   dxl_val *v = &c->val[id];
   dxil_module *m = DXL_MODULE(c);
   if (v->kind != DXL_NONE)
      return v;
   if (s->kind == SPVP_CONSTANT)
   {
      v->kind = DXL_VALUE;
      v->n    = 1;
      v->r[0] = s->scalar == SPVP_FLOAT ? dxil_f32(m, s->a) : dxil_i32(m, (int32_t)s->a);
      return v;
   }
   if (s->kind == SPVP_CONSTANT_COMPOSITE)
   {
      const uint32_t *w = c->p.w + s->first_word;
      unsigned n = s->comps, k;
      v->kind = DXL_VALUE;
      v->n    = (uint8_t)n;
      for (k = 0; k < n && k < 4; k++)
      {
         const spvp_id *e = &c->p.ids[w[3 + k]];
         v->r[k] = e->scalar == SPVP_FLOAT ? dxil_f32(m, e->a) : dxil_i32(m, (int32_t)e->a);
      }
      return v;
   }
   DXL_FAIL(c);
   v->kind = DXL_VALUE;
   v->n    = 1;
   return v;
}

/* component k of a value; a scalar is every component */
static dxil_ref comp(const dxl_val *v, unsigned k)
{
   return v->r[k < v->n ? k : (unsigned)(v->n ? v->n - 1 : 0)];
}

static dxl_val *result(dxl_ctx *c, uint32_t id, unsigned n)
{
   dxl_val *v = &c->val[id];
   v->kind = DXL_VALUE;
   v->n    = (uint8_t)n;
   return v;
}

static dxil_ref call1(dxl_ctx *c, unsigned fn, unsigned op, dxil_ref a)
{
   dxil_module *m = DXL_MODULE(c);
   dxil_ref args[2];
   args[0] = dxil_i32(m, (int32_t)op);
   args[1] = a;
   return dxil_call(m, fn, args, 2);
}

static dxil_ref call2(dxl_ctx *c, unsigned fn, unsigned op, dxil_ref a, dxil_ref b)
{
   dxil_module *m = DXL_MODULE(c);
   dxil_ref args[3];
   args[0] = dxil_i32(m, (int32_t)op);
   args[1] = a;
   args[2] = b;
   return dxil_call(m, fn, args, 3);
}

/* ---- resources ---- */

/* the cb register and byte offset a chain into a block reaches */
static int block_member(dxl_ctx *c, const dxl_ptr *pt, unsigned *cb, uint32_t *offset, uint32_t *stride,
      uint32_t *bytes)
{
   uint32_t var = pt->var, member;
   const spvp_struct_info *s = spvp_struct(&c->p, spvp_pointee(&c->p, var));
   unsigned i;
   if (!s || !pt->count || c->p.ids[pt->idx[0]].kind != SPVP_CONSTANT)
      return -1;
   member = c->p.ids[pt->idx[0]].a;
   if (member >= s->count)
      return -1;
   if (storage(c, var) == SPVP_SC_PUSH_CONSTANT)
      *cb = c->b->push_cbv;
   else
   {
      uint32_t binding = c->p.deco[var].binding;
      if (binding >= DX_MAX_BINDINGS)
         return -1;
      *cb = c->b->cbv[binding];
   }
   if (*cb >= 32)
      return -1;
   *offset = s->offset[member];
   *stride = c->p.ids[s->member_type[member]].kind == SPVP_TYPE_ARRAY
      ? c->p.deco[s->member_type[member]].array_stride : 0;
   *bytes = 0;
   for (i = 0; i < s->count; i++)
   {
      uint32_t e = s->offset[i] + spvp_type_size(&c->p, s->member_type[i]);
      if (e > *bytes)
         *bytes = e;
   }
   return 0;
}

/* What the function uses, before any of it is written: the blocks its
 * labels are, and the resources, which DXIL names up front. */
static void scan(dxl_ctx *c)
{
   const uint32_t *words = c->p.w;
   unsigned at, blocks = 0, i;

   for (at = c->p.code_begin; at < c->p.code_end; at += words[at] >> 16)
   {
      const uint32_t *w = words + at;
      unsigned len = words[at] >> 16, op = words[at] & 0xffffu;
      if (!len)
         break;
      switch (op)
      {
         case 248: /* OpLabel */
            c->block_of[w[1]] = (uint16_t)blocks++;
            break;
         case 61: /* OpLoad */
            if (c->p.ids[w[3]].kind == SPVP_VARIABLE && storage(c, w[3]) == SPVP_SC_UNIFORM_CONSTANT)
            {
               uint32_t binding = c->p.deco[w[3]].binding;
               uint32_t type = spvp_pointee(&c->p, w[3]);
               if (binding >= DX_MAX_BINDINGS)
               {
                  DXL_FAIL(c);
                  break;
               }
               c->loaded_var[w[2]] = (uint16_t)w[3];
               if (c->p.ids[type].kind == SPVP_TYPE_SAMPLED_IMAGE)
               {
                  uint32_t image = c->p.ids[type].a;
                  c->srv_used |= 1u << binding;
                  if (c->p.ids[image].scalar == SPVP_UINT)
                     c->srv_uint |= 1u << binding;
                  if (c->p.ids[image].b)
                     c->srv_ms |= 1u << binding;
               }
               else
                  c->uav_used |= 1u << binding;
            }
            break;
         case 87: /* OpImageSampleImplicitLod */
         case 88: /* OpImageSampleExplicitLod */
            if (c->loaded_var[w[3]])
               c->sampler_used |= 1u << c->p.deco[c->loaded_var[w[3]]].binding;
            break;
         case 65: /* OpAccessChain */
            if (c->p.ids[w[3]].kind == SPVP_VARIABLE
                  && (storage(c, w[3]) == SPVP_SC_UNIFORM || storage(c, w[3]) == SPVP_SC_PUSH_CONSTANT))
            {
               dxl_ptr pt;
               unsigned cb;
               uint32_t offset, stride, bytes;
               pt.var = w[3];
               pt.count = (uint8_t)(len - 4);
               pt.idx[0] = len > 4 ? w[4] : 0;
               pt.idx[1] = 0;
               if (block_member(c, &pt, &cb, &offset, &stride, &bytes))
               {
                  DXL_FAIL(c);
                  break;
               }
               c->cb_used |= 1u << cb;
               if ((bytes + 15) / 16 > c->cb_rows[cb])
                  c->cb_rows[cb] = (uint16_t)((bytes + 15) / 16);
            }
            break;
         default:
            break;
      }
   }
   /* the flip of a position written */
   if (c->b->flip_cbv < 32)
      for (i = 0; i < c->p.n_vars; i++)
         if (storage(c, c->p.vars[i]) == SPVP_SC_OUTPUT && builtin(c, c->p.vars[i]) == SPVP_BI_POSITION)
         {
            c->cb_used |= 1u << c->b->flip_cbv;
            if (!c->cb_rows[c->b->flip_cbv])
               c->cb_rows[c->b->flip_cbv] = 1;
         }
}

static void signatures(dxl_ctx *c)
{
   dxil_module *m = DXL_MODULE(c);
   unsigned i;
   for (i = 0; i < c->p.n_vars; i++)
   {
      uint32_t v  = c->p.vars[i];
      int      bi = builtin(c, v);
      int      sc = c->p.ids[v].scalar;
      unsigned comps = c->p.ids[v].comps;
      unsigned type = sc == SPVP_FLOAT ? DXIL_COMP_F32 : (sc == SPVP_UINT ? DXIL_COMP_U32 : DXIL_COMP_I32);
      unsigned interp = DXIL_INTERP_LINEAR;
      int      output = storage(c, v) == SPVP_SC_OUTPUT;
      if (!output && storage(c, v) != SPVP_SC_INPUT)
         continue;
      if ((c->p.ids[v].flags & SPVP_F_FLAT) || sc != SPVP_FLOAT)
         interp = DXIL_INTERP_CONSTANT;
      else if (c->p.ids[v].flags & SPVP_F_NOPERSPECTIVE)
         interp = DXIL_INTERP_NOPERSPECTIVE;
      /* nothing interpolates into a vertex shader, or out of a pixel shader */
      if (output == (c->p.stage == 4))
         interp = DXIL_INTERP_NONE;
      if (bi == SPVP_BI_POSITION || bi == SPVP_BI_FRAG_COORD)
         c->sig_id[v] = (uint8_t)dxil_signature(m, output, "SV_Position", 0, DXIL_SEM_POSITION, DXIL_COMP_F32,
               DXIL_INTERP_NOPERSPECTIVE, 4, 0);
      else if (bi == SPVP_BI_CLIP_DISTANCE)
         c->sig_id[v] = (uint8_t)dxil_signature(m, output, "SV_ClipDistance", 0, DXIL_SEM_CLIP_DISTANCE,
               DXIL_COMP_F32, DXIL_INTERP_LINEAR, clip_count(c, v), (int)next_row(c, SPVP_SC_OUTPUT));
      else if (bi == SPVP_BI_FRONT_FACING)
         c->sig_id[v] = (uint8_t)dxil_signature(m, output, "SV_IsFrontFace", 0, DXIL_SEM_FRONT_FACE, DXIL_COMP_U32,
               DXIL_INTERP_CONSTANT, 1, (int)next_row(c, SPVP_SC_INPUT));
      else if (bi == SPVP_BI_FRAG_DEPTH)
         c->sig_id[v] = (uint8_t)dxil_signature(m, output, "SV_Depth", 0, DXIL_SEM_DEPTH, DXIL_COMP_F32,
               DXIL_INTERP_NONE, 1, -1);
      else if (c->p.stage == 4 && output)
         c->sig_id[v] = (uint8_t)dxil_signature(m, output, "SV_Target", c->p.deco[v].location, DXIL_SEM_TARGET,
               type, DXIL_INTERP_NONE, comps, (int)c->p.deco[v].location);
      else
         c->sig_id[v] = (uint8_t)dxil_signature(m, output, "TEXCOORD", c->p.deco[v].location, DXIL_SEM_ARBITRARY,
               type, interp, comps, (int)io_row(c, v));
   }
}

/* The first block's top: each resource's handle, each local's slots. */
static void prologue(dxl_ctx *c)
{
   dxil_module *m = DXL_MODULE(c);
   dxil_ref args[5];
   unsigned i, k;
   uint32_t id;

   args[0] = dxil_i32(m, DXIL_OP_CREATE_HANDLE);
   args[4] = dxil_i1(m, 0);
#define HANDLE(cls, range, reg) (args[1] = dxil_i8(m, (cls)), args[2] = dxil_i32(m, (int32_t)(range)), \
      args[3] = dxil_i32(m, (int32_t)(reg)), dxil_call(m, DXIL_FN_CREATE_HANDLE, args, 5))
   for (i = 0; i < 32; i++)
      if ((c->cb_used >> i) & 1u)
         c->cb[i] = HANDLE(DXIL_CLASS_CBV, dxil_cbv(m, i, 16u * c->cb_rows[i]), i);
   for (i = 0; i < DX_MAX_BINDINGS; i++)
   {
      if (((c->srv_used >> i) & 1u) && c->b->srv[i] == DX_NONE)
         DXL_FAIL(c);
      else if ((c->srv_used >> i) & 1u)
         c->srv[i] = HANDLE(DXIL_CLASS_SRV, dxil_srv(m, c->b->srv[i], (c->srv_ms >> i) & 1u, (c->srv_uint >> i) & 1u),
               c->b->srv[i]);
      if (((c->sampler_used >> i) & 1u) && c->b->sampler[i] == DX_NONE)
         DXL_FAIL(c);
      else if ((c->sampler_used >> i) & 1u)
         c->sampler[i] = HANDLE(DXIL_CLASS_SAMPLER, dxil_sampler(m, c->b->sampler[i]), c->b->sampler[i]);
      if (((c->uav_used >> i) & 1u) && c->b->uav[i] == DX_NONE)
         DXL_FAIL(c);
      else if ((c->uav_used >> i) & 1u)
         c->uav[i] = HANDLE(DXIL_CLASS_UAV, dxil_uav(m, c->b->uav[i]), c->b->uav[i]);
   }
#undef HANDLE

   for (id = 1; id < c->p.bound; id++)
   {
      const spvp_id *s = &c->p.ids[id];
      uint32_t pointee;
      unsigned type;
      if (s->kind != SPVP_VARIABLE || (s->a != SPVP_SC_FUNCTION && s->a != SPVP_SC_OUTPUT))
         continue;
      pointee = c->p.ids[s->type].a;
      if (builtin(c, id) == SPVP_BI_CLIP_DISTANCE)
      {
         for (k = 0; k < clip_count(c, id); k++)
            c->var_slot[id][k] = dxil_alloca(m, DXIL_T_FLOAT);
         continue;
      }
      if (c->p.ids[pointee].kind == SPVP_TYPE_ARRAY)
      {
         uint32_t element = c->p.ids[pointee].a;
         type = c->p.ids[element].scalar == SPVP_FLOAT ? DXIL_T_FLOAT : DXIL_T_I32;
         if (c->p.ids[element].scalar == SPVP_BOOL)
            DXL_FAIL(c);
         c->var_array[id] = (uint16_t)dxil_array_type(m, type, c->p.ids[pointee].b);
         for (k = 0; k < c->p.ids[element].comps && k < 4; k++)
            c->var_slot[id][k] = dxil_alloca(m, c->var_array[id]);
         continue;
      }
      /* (a bool is kept as an int: 0 or 1) */
      type = s->scalar == SPVP_FLOAT ? DXIL_T_FLOAT : DXIL_T_I32;
      for (k = 0; k < s->comps && k < 4; k++)
         c->var_slot[id][k] = dxil_alloca(m, type);
   }
}

/* a row of a cbuffer, loaded once a block */
static dxil_ref cb_row(dxl_ctx *c, unsigned cb, dxil_ref row, int is_int)
{
   dxil_module *m = DXL_MODULE(c);
   dxil_ref args[3], v;
   unsigned i;
   for (i = 0; i < c->n_rows; i++)
      if (c->rows[i].cb == cb && c->rows[i].row == row && c->rows[i].is_int == is_int)
         return c->rows[i].value;
   args[0] = dxil_i32(m, DXIL_OP_CBUFFER_LOAD_LEGACY);
   args[1] = c->cb[cb];
   args[2] = row;
   v = dxil_call(m, is_int ? DXIL_FN_CBUFFER_I : DXIL_FN_CBUFFER_F, args, 3);
   if (c->n_rows < DXL_ROW_CACHE)
   {
      c->rows[c->n_rows].cb = (uint8_t)cb;
      c->rows[c->n_rows].is_int = (uint8_t)is_int;
      c->rows[c->n_rows].row = row;
      c->rows[c->n_rows].value = v;
      c->n_rows++;
   }
   return v;
}

static dxil_ref input(dxl_ctx *c, uint32_t var, unsigned k)
{
   dxil_module *m = DXL_MODULE(c);
   dxil_ref args[5], v;
   unsigned i;
   for (i = 0; i < c->n_inputs; i++)
      if (c->inputs[i].var == var && c->inputs[i].comp == k)
         return c->inputs[i].value;
   args[0] = dxil_i32(m, DXIL_OP_LOAD_INPUT);
   args[1] = dxil_i32(m, c->sig_id[var]);
   args[2] = dxil_i32(m, 0);
   args[3] = dxil_i8(m, (int)k);
   args[4] = dxil_undef(m, DXIL_T_I32);
   v = dxil_call(m, c->p.ids[var].scalar == SPVP_FLOAT ? DXIL_FN_LOAD_INPUT_F : DXIL_FN_LOAD_INPUT_I, args, 5);
   if (c->n_inputs < DXL_INPUT_CACHE)
   {
      c->inputs[c->n_inputs].var = var;
      c->inputs[c->n_inputs].comp = (uint8_t)k;
      c->inputs[c->n_inputs].value = v;
      c->n_inputs++;
   }
   return v;
}

/* ---- memory ---- */

static void load(dxl_ctx *c, uint32_t id, uint32_t pointer)
{
   dxil_module *m = DXL_MODULE(c);
   unsigned n = c->p.ids[id].comps, k;
   const spvp_id *pid = &c->p.ids[pointer];
   dxl_val *d;

   if (pid->kind == SPVP_VARIABLE)
   {
      unsigned sc = storage(c, pointer);
      if (sc == SPVP_SC_UNIFORM_CONSTANT)
      {
         d = &c->val[id];
         d->kind = DXL_IMAGE;
         d->binding = (uint8_t)c->p.deco[pointer].binding;
         return;
      }
      d = result(c, id, n);
      for (k = 0; k < n && k < 4; k++)
      {
         if (sc == SPVP_SC_INPUT)
         {
            d->r[k] = input(c, pointer, k);
            if (c->p.ids[id].scalar == SPVP_BOOL)
               d->r[k] = dxil_cmp(m, DXIL_ICMP_NE, d->r[k], dxil_i32(m, 0));
         }
         else if (c->p.ids[id].scalar == SPVP_BOOL)
            d->r[k] = dxil_cmp(m, DXIL_ICMP_NE, dxil_load(m, c->var_slot[pointer][k], DXIL_T_I32), dxil_i32(m, 0));
         else
            d->r[k] = dxil_load(m, c->var_slot[pointer][k], scalar_type(c, id));
      }
      return;
   }
   if (pid->kind == SPVP_VALUE && c->ptr[pointer].var)
   {
      const dxl_ptr *pt = &c->ptr[pointer];
      unsigned sc = storage(c, pt->var);
      if (sc == SPVP_SC_FUNCTION && c->var_array[pt->var])
      {
         dxil_ref index = get(c, pt->idx[0])->r[0];
         d = result(c, id, n);
         for (k = 0; k < n && k < 4; k++)
            d->r[k] = dxil_load(m, dxil_element(m, c->var_array[pt->var], c->var_slot[pt->var][k], index),
                  scalar_type(c, id));
         return;
      }
      if (sc == SPVP_SC_UNIFORM || sc == SPVP_SC_PUSH_CONSTANT)
      {
         unsigned cb;
         uint32_t offset, stride, bytes;
         dxil_ref row, loaded;
         int is_int = c->p.ids[id].scalar != SPVP_FLOAT;
         if (block_member(c, pt, &cb, &offset, &stride, &bytes))
         {
            DXL_FAIL(c);
            return;
         }
         if (pt->count == 2 && c->p.ids[pt->idx[1]].kind == SPVP_CONSTANT)
            offset += stride * c->p.ids[pt->idx[1]].a;
         if ((offset & 3) || (offset & 15) + 4 * n > 16)
         {
            DXL_FAIL(c);
            return;
         }
         row = dxil_i32(m, (int32_t)(offset / 16));
         if (pt->count == 2 && c->p.ids[pt->idx[1]].kind != SPVP_CONSTANT)
         {
            /* an array of rows, indexed by a value */
            if (stride != 16)
            {
               DXL_FAIL(c);
               return;
            }
            row = dxil_binop(m, DXIL_ADD, get(c, pt->idx[1])->r[0], row);
         }
         loaded = cb_row(c, cb, row, is_int);
         d = result(c, id, n);
         for (k = 0; k < n && k < 4; k++)
            d->r[k] = dxil_extract(m, loaded, (offset & 15) / 4 + k);
         return;
      }
   }
   DXL_FAIL(c);
}

static void store(dxl_ctx *c, uint32_t pointer, uint32_t value)
{
   dxil_module *m = DXL_MODULE(c);
   const spvp_id *pid = &c->p.ids[pointer];
   const dxl_val *v = get(c, value);
   unsigned n = c->p.ids[value].comps ? c->p.ids[value].comps : v->n, k;

   if (pid->kind == SPVP_VARIABLE && (storage(c, pointer) == SPVP_SC_FUNCTION || storage(c, pointer) == SPVP_SC_OUTPUT)
         && !c->var_array[pointer])
   {
      for (k = 0; k < n && k < 4; k++)
         dxil_store(m, c->var_slot[pointer][k], c->p.ids[pointer].scalar != SPVP_BOOL ? comp(v, k)
               : dxil_cast(m, DXIL_ZEXT, comp(v, k), DXIL_T_I32));
      return;
   }
   if (pid->kind == SPVP_VALUE && c->ptr[pointer].var)
   {
      const dxl_ptr *pt = &c->ptr[pointer];
      unsigned sc = storage(c, pt->var);
      if (sc == SPVP_SC_FUNCTION && c->var_array[pt->var])
      {
         dxil_ref index = get(c, pt->idx[0])->r[0];
         for (k = 0; k < n && k < 4; k++)
            dxil_store(m, dxil_element(m, c->var_array[pt->var], c->var_slot[pt->var][k], index), comp(v, k));
         return;
      }
      if (sc == SPVP_SC_OUTPUT && builtin(c, pt->var) == SPVP_BI_CLIP_DISTANCE
            && c->p.ids[pt->idx[0]].kind == SPVP_CONSTANT && c->p.ids[pt->idx[0]].a < clip_count(c, pt->var))
      {
         dxil_store(m, c->var_slot[pt->var][c->p.ids[pt->idx[0]].a], v->r[0]);
         return;
      }
   }
   DXL_FAIL(c);
}

/* The outputs, from their slots to the signature. */
static void store_outputs(dxl_ctx *c)
{
   dxil_module *m = DXL_MODULE(c);
   unsigned i, k;
   for (i = 0; i < c->p.n_vars; i++)
   {
      uint32_t v = c->p.vars[i];
      int bi = builtin(c, v);
      int is_float = bi == SPVP_BI_CLIP_DISTANCE || c->p.ids[v].scalar == SPVP_FLOAT;
      unsigned n = bi == SPVP_BI_CLIP_DISTANCE ? clip_count(c, v) : c->p.ids[v].comps;
      dxil_ref args[5];
      if (storage(c, v) != SPVP_SC_OUTPUT)
         continue;
      args[0] = dxil_i32(m, DXIL_OP_STORE_OUTPUT);
      args[1] = dxil_i32(m, c->sig_id[v]);
      args[2] = dxil_i32(m, 0);
      for (k = 0; k < n && k < 4; k++)
      {
         dxil_ref x = dxil_load(m, c->var_slot[v][k], is_float ? DXIL_T_FLOAT : DXIL_T_I32);
         if (bi == SPVP_BI_POSITION && k == 1)
         {
            /* D3D's clip space has y up; the renderer's flip after it */
            x = dxil_binop(m, DXIL_SUB, dxil_f32(m, 0x80000000u), x);
            if (c->b->flip_cbv < 32)
               x = dxil_binop(m, DXIL_MUL, x,
                     dxil_extract(m, cb_row(c, c->b->flip_cbv, dxil_i32(m, 0), 0), 0));
         }
         args[3] = dxil_i8(m, (int)k);
         args[4] = x;
         dxil_call(m, is_float ? DXIL_FN_STORE_OUTPUT_F : DXIL_FN_STORE_OUTPUT_I, args, 5);
      }
   }
}

/* ---- images ---- */

static int image_binding(dxl_ctx *c, uint32_t id)
{
   const dxl_val *v = &c->val[id];
   if (v->kind != DXL_IMAGE || v->binding >= DX_MAX_BINDINGS)
   {
      DXL_FAIL(c);
      return -1;
   }
   return v->binding;
}

static void results4(dxl_ctx *c, uint32_t id, dxil_ref call, unsigned n)
{
   dxil_module *m = DXL_MODULE(c);
   dxl_val *d = result(c, id, n);
   unsigned k;
   for (k = 0; k < n; k++)
      d->r[k] = dxil_extract(m, call, k);
}

static void sample(dxl_ctx *c, uint32_t id, const uint32_t *w, int explicit_lod)
{
   dxil_module *m = DXL_MODULE(c);
   int binding = image_binding(c, w[3]);
   const dxl_val *coord = get(c, w[4]);
   dxil_ref args[11];
   if (binding < 0)
      return;
   args[0] = dxil_i32(m, explicit_lod ? DXIL_OP_SAMPLE_LEVEL : DXIL_OP_SAMPLE);
   args[1] = c->srv[binding];
   args[2] = c->sampler[binding];
   args[3] = comp(coord, 0);
   args[4] = comp(coord, 1);
   args[5] = args[6] = dxil_undef(m, DXIL_T_FLOAT);
   args[7] = args[8] = dxil_i32(m, 0);
   args[9] = dxil_undef(m, DXIL_T_I32);
   /* the level; without one, no clamp of it */
   args[10] = explicit_lod ? get(c, w[6])->r[0] : dxil_undef(m, DXIL_T_FLOAT);
   results4(c, id, dxil_call(m, explicit_lod ? DXIL_FN_SAMPLE_LEVEL : DXIL_FN_SAMPLE, args, 11), 4);
}

/* a texel of an SRV (its level or sample given) or of a UAV */
static dxil_ref texel(dxl_ctx *c, dxil_ref handle, dxil_ref level, const dxl_val *coord, int is_uint)
{
   dxil_module *m = DXL_MODULE(c);
   dxil_ref args[9];
   args[0] = dxil_i32(m, DXIL_OP_TEXTURE_LOAD);
   args[1] = handle;
   args[2] = level;
   args[3] = comp(coord, 0);
   args[4] = comp(coord, 1);
   args[5] = args[6] = args[7] = args[8] = dxil_undef(m, DXIL_T_I32);
   return dxil_call(m, is_uint ? DXIL_FN_TEXTURE_LOAD_I : DXIL_FN_TEXTURE_LOAD_F, args, 9);
}

static void fetch(dxl_ctx *c, uint32_t id, const uint32_t *w)
{
   int binding = image_binding(c, w[3]);
   uint32_t type = c->p.ids[w[3]].type;
   const dxl_val *coord = get(c, w[4]);
   if (binding < 0)
      return;
   /* (the operand is the level, or of a multisampled image the sample) */
   results4(c, id, texel(c, c->srv[binding], get(c, w[6])->r[0], coord, c->p.ids[type].scalar == SPVP_UINT), 4);
}

static void query_size(dxl_ctx *c, uint32_t id, const uint32_t *w, int with_lod)
{
   dxil_module *m = DXL_MODULE(c);
   int binding = image_binding(c, w[3]);
   dxil_ref args[3];
   if (binding < 0)
      return;
   args[0] = dxil_i32(m, DXIL_OP_GET_DIMENSIONS);
   args[1] = c->srv[binding];
   args[2] = with_lod ? get(c, w[4])->r[0] : dxil_undef(m, DXIL_T_I32);
   results4(c, id, dxil_call(m, DXIL_FN_GET_DIMENSIONS, args, 3), 2);
}

static void image_read(dxl_ctx *c, uint32_t id, const uint32_t *w)
{
   dxil_module *m = DXL_MODULE(c);
   int binding = image_binding(c, w[3]);
   if (binding < 0)
      return;
   dxil_uses_uav_load(m);
   results4(c, id, texel(c, c->uav[binding], dxil_undef(m, DXIL_T_I32), get(c, w[4]), 0), 4);
}

static void image_write(dxl_ctx *c, const uint32_t *w)
{
   dxil_module *m = DXL_MODULE(c);
   int binding = image_binding(c, w[1]);
   const dxl_val *coord = get(c, w[2]), *v = get(c, w[3]);
   dxil_ref args[10];
   unsigned k;
   if (binding < 0)
      return;
   args[0] = dxil_i32(m, DXIL_OP_TEXTURE_STORE);
   args[1] = c->uav[binding];
   args[2] = comp(coord, 0);
   args[3] = comp(coord, 1);
   args[4] = dxil_undef(m, DXIL_T_I32);
   for (k = 0; k < 4; k++)
      args[5 + k] = comp(v, k);
   args[9] = dxil_i8(m, 15);
   dxil_call(m, DXIL_FN_TEXTURE_STORE_F, args, 10);
}

/* ---- arithmetic ---- */

static void binary(dxl_ctx *c, const uint32_t *w, unsigned op)
{
   dxil_module *m = DXL_MODULE(c);
   unsigned n = c->p.ids[w[2]].comps, k;
   dxl_val a = *get(c, w[3]), b = *get(c, w[4]);
   dxl_val *d = result(c, w[2], n);
   for (k = 0; k < n; k++)
      d->r[k] = dxil_binop(m, op, comp(&a, k), comp(&b, k));
}

static void compare(dxl_ctx *c, const uint32_t *w, unsigned predicate)
{
   dxil_module *m = DXL_MODULE(c);
   unsigned n = c->p.ids[w[2]].comps, k;
   dxl_val a = *get(c, w[3]), b = *get(c, w[4]);
   dxl_val *d = result(c, w[2], n);
   for (k = 0; k < n; k++)
      d->r[k] = dxil_cmp(m, predicate, comp(&a, k), comp(&b, k));
}

static void unary(dxl_ctx *c, const uint32_t *w, unsigned id_at, unsigned op)
{
   unsigned n = c->p.ids[w[2]].comps, k;
   dxl_val a = *get(c, w[id_at]);
   dxl_val *d = result(c, w[2], n);
   for (k = 0; k < n; k++)
      d->r[k] = call1(c, DXIL_FN_UNARY_F, op, comp(&a, k));
}

static void ext_inst(dxl_ctx *c, const uint32_t *w)
{
   dxil_module *m = DXL_MODULE(c);
   unsigned n = c->p.ids[w[2]].comps, k;
   dxl_val a = *get(c, w[5]), b, t;
   dxl_val *d;
   const dxil_ref zero = dxil_f32(m, 0), one = dxil_f32(m, 0x3f800000u);

   switch (w[4])
   {
      case 4:  unary(c, w, 5, DXIL_OP_FABS); return;
      case 8:  unary(c, w, 5, DXIL_OP_ROUND_NI); return;
      case 10: unary(c, w, 5, DXIL_OP_FRC); return;
      case 13: unary(c, w, 5, DXIL_OP_SIN); return;
      case 30: unary(c, w, 5, DXIL_OP_LOG); return;
      case 6: /* FSign */
         d = result(c, w[2], n);
         for (k = 0; k < n; k++)
         {
            dxil_ref x = comp(&a, k);
            dxil_ref pos = dxil_select(m, dxil_cmp(m, DXIL_FCMP_OLT, zero, x), one, zero);
            d->r[k] = dxil_select(m, dxil_cmp(m, DXIL_FCMP_OLT, x, zero), dxil_f32(m, 0xbf800000u), pos);
         }
         return;
      case 26: /* Pow: 2^(b * log2 a) */
         b = *get(c, w[6]);
         d = result(c, w[2], n);
         for (k = 0; k < n; k++)
            d->r[k] = call1(c, DXIL_FN_UNARY_F, DXIL_OP_EXP,
                  dxil_binop(m, DXIL_MUL | DXIL_FAST, call1(c, DXIL_FN_UNARY_F, DXIL_OP_LOG, comp(&a, k)), comp(&b, k)));
         return;
      case 37: /* FMin */
      case 40: /* FMax */
         b = *get(c, w[6]);
         d = result(c, w[2], n);
         for (k = 0; k < n; k++)
            d->r[k] = call2(c, DXIL_FN_BINARY_F, w[4] == 37 ? DXIL_OP_FMIN : DXIL_OP_FMAX, comp(&a, k), comp(&b, k));
         return;
      case 43: /* FClamp: min(max(x, lo), hi) */
         b = *get(c, w[6]);
         t = *get(c, w[7]);
         d = result(c, w[2], n);
         for (k = 0; k < n; k++)
            d->r[k] = call2(c, DXIL_FN_BINARY_F, DXIL_OP_FMIN,
                  call2(c, DXIL_FN_BINARY_F, DXIL_OP_FMAX, comp(&a, k), comp(&b, k)), comp(&t, k));
         return;
      case 46: /* FMix: a + (b - a) * t */
         b = *get(c, w[6]);
         t = *get(c, w[7]);
         d = result(c, w[2], n);
         for (k = 0; k < n; k++)
            d->r[k] = dxil_binop(m, DXIL_ADD | DXIL_FAST,
                  dxil_binop(m, DXIL_MUL | DXIL_FAST, dxil_binop(m, DXIL_SUB | DXIL_FAST, comp(&b, k), comp(&a, k)), comp(&t, k)),
                  comp(&a, k));
         return;
      case 48: /* Step(edge, x): x >= edge */
         b = *get(c, w[6]);
         d = result(c, w[2], n);
         for (k = 0; k < n; k++)
            d->r[k] = dxil_select(m, dxil_cmp(m, DXIL_FCMP_OGE, comp(&b, k), comp(&a, k)), one, zero);
         return;
      default:
         break;
   }
   DXL_FAIL(c);
}

/* ---- the function ---- */

static void translate(dxl_ctx *c)
{
   dxil_module *m = DXL_MODULE(c);
   const uint32_t *words = c->p.w;
   unsigned at;

   for (at = c->p.code_begin; at < c->p.code_end && !c->failed;)
   {
      unsigned len = words[at] >> 16, op = words[at] & 0xffffu, n, k;
      const uint32_t *w = words + at;
      dxl_val a, b, t, *d;
      at += len;

      if (op == 248) /* OpLabel */
      {
         c->dead = 0;
         c->n_rows = 0;
         c->n_inputs = 0;
         if (!c->started)
         {
            c->started = 1;
            prologue(c);
         }
         continue;
      }
      if (c->dead)
         continue;
      n = len > 2 ? c->p.ids[w[2]].comps : 0;

      switch (op)
      {
         case 54:  /* OpFunction */
         case 56:  /* OpFunctionEnd */
         case 59:  /* OpVariable: given slots at the top */
         case 247: /* OpSelectionMerge */
            break;
         case 249: /* OpBranch */
            dxil_br(m, c->block_of[w[1]]);
            break;
         case 250: /* OpBranchConditional */
            dxil_br_if(m, get(c, w[1])->r[0], c->block_of[w[2]], c->block_of[w[3]]);
            break;
         case 252: /* OpKill */
         {
            dxil_ref args[2];
            args[0] = dxil_i32(m, DXIL_OP_DISCARD);
            args[1] = dxil_i1(m, 1);
            dxil_call(m, DXIL_FN_DISCARD, args, 2);
            dxil_ret(m);
            c->dead = 1;
            break;
         }
         case 253: /* OpReturn */
            store_outputs(c);
            dxil_ret(m);
            c->dead = 1;
            break;
         case 61: /* OpLoad */
            load(c, w[2], w[3]);
            break;
         case 62: /* OpStore */
            store(c, w[1], w[2]);
            break;
         case 65: /* OpAccessChain */
         {
            dxl_ptr *pt = &c->ptr[w[2]];
            pt->var    = w[3];
            pt->count  = (uint8_t)(len - 4);
            pt->idx[0] = len > 4 ? w[4] : 0;
            pt->idx[1] = len > 5 ? w[5] : 0;
            if (len > 6)
               DXL_FAIL(c);
            break;
         }
         case 79: /* OpVectorShuffle of one vector */
            if (w[3] != w[4])
            {
               DXL_FAIL(c);
               break;
            }
            a = *get(c, w[3]);
            n = len - 5;
            d = result(c, w[2], n);
            for (k = 0; k < n && k < 4; k++)
               d->r[k] = comp(&a, w[5 + k]);
            break;
         case 81: /* OpCompositeExtract */
            a = *get(c, w[3]);
            d = result(c, w[2], 1);
            d->r[0] = comp(&a, w[4]);
            break;
         case 80: /* OpCompositeConstruct */
         {
            unsigned first = 0, part;
            dxl_val made;
            memset(&made, 0, sizeof(made));
            for (part = 3; part < len; part++)
            {
               unsigned pn;
               a = *get(c, w[part]);
               pn = c->p.ids[w[part]].comps ? c->p.ids[w[part]].comps : a.n;
               for (k = 0; k < pn && first < 4; k++)
                  made.r[first++] = comp(&a, k);
            }
            d = result(c, w[2], n);
            memcpy(d->r, made.r, sizeof(made.r));
            break;
         }
         case 100: /* OpImage: the same binding */
            c->val[w[2]] = c->val[w[3]];
            break;
         case 87:  sample(c, w[2], w, 0); break;
         case 88:  sample(c, w[2], w, 1); break;
         case 95:  fetch(c, w[2], w); break;
         case 103: query_size(c, w[2], w, 1); break;
         case 104: query_size(c, w[2], w, 0); break;
         case 98:  image_read(c, w[2], w); break;
         case 99:  image_write(c, w); break;
         case 110: /* OpConvertFToS */
         case 111: /* OpConvertSToF */
            a = *get(c, w[3]);
            d = result(c, w[2], n);
            for (k = 0; k < n; k++)
               d->r[k] = dxil_cast(m, op == 110 ? DXIL_FPTOSI : DXIL_SITOFP, comp(&a, k),
                     op == 110 ? DXIL_T_I32 : DXIL_T_FLOAT);
            break;
         case 124: /* OpBitcast: between the integers, the same bits */
         {
            int to_float = c->p.ids[w[2]].scalar == SPVP_FLOAT;
            a = *get(c, w[3]);
            d = result(c, w[2], n);
            for (k = 0; k < n; k++)
               d->r[k] = to_float == (c->p.ids[w[3]].scalar == SPVP_FLOAT) ? comp(&a, k)
                  : dxil_cast(m, DXIL_BITCAST, comp(&a, k), to_float ? DXIL_T_FLOAT : DXIL_T_I32);
            break;
         }
         case 126: /* OpSNegate */
         case 127: /* OpFNegate */
            a = *get(c, w[3]);
            d = result(c, w[2], n);
            for (k = 0; k < n; k++)
               d->r[k] = dxil_binop(m, DXIL_SUB, op == 126 ? dxil_i32(m, 0) : dxil_f32(m, 0x80000000u), comp(&a, k));
            break;
         /* (float arithmetic is not precise in SPIR-V unless it says so,
          * and the renderers' never does: nor is it here) */
         case 128: binary(c, w, DXIL_ADD); break;
         case 129: binary(c, w, DXIL_ADD | DXIL_FAST); break;
         case 130: binary(c, w, DXIL_SUB); break;
         case 131: binary(c, w, DXIL_SUB | DXIL_FAST); break;
         case 132: binary(c, w, DXIL_MUL); break;
         case 133: binary(c, w, DXIL_MUL | DXIL_FAST); break;
         case 135: binary(c, w, DXIL_SDIV); break;
         case 136: binary(c, w, DXIL_SDIV | DXIL_FAST); break; /* (of floats, fdiv) */
         case 138: binary(c, w, DXIL_SREM); break;
         case 148: /* OpDot */
         {
            dxil_ref args[9];
            unsigned size = c->p.ids[w[3]].comps;
            a = *get(c, w[3]);
            b = *get(c, w[4]);
            if (size < 2 || size > 4)
            {
               DXL_FAIL(c);
               break;
            }
            args[0] = dxil_i32(m, (int32_t)(DXIL_OP_DOT2 + size - 2));
            for (k = 0; k < size; k++)
            {
               args[1 + k] = comp(&a, k);
               args[1 + size + k] = comp(&b, k);
            }
            d = result(c, w[2], 1);
            d->r[0] = dxil_call(m, DXIL_FN_DOT2 + size - 2, args, 1 + 2 * size);
            break;
         }
         case 155: /* OpAll */
            a = *get(c, w[3]);
            d = result(c, w[2], 1);
            d->r[0] = a.r[0];
            for (k = 1; k < c->p.ids[w[3]].comps && k < 4; k++)
               d->r[0] = dxil_binop(m, DXIL_AND, d->r[0], a.r[k]);
            break;
         case 166: case 197: binary(c, w, DXIL_OR); break;
         case 167: case 199: binary(c, w, DXIL_AND); break;
         case 168: /* OpLogicalNot */
            a = *get(c, w[3]);
            d = result(c, w[2], n);
            for (k = 0; k < n; k++)
               d->r[k] = dxil_binop(m, DXIL_XOR, comp(&a, k), dxil_i1(m, 1));
            break;
         case 169: /* OpSelect */
            t = *get(c, w[3]);
            a = *get(c, w[4]);
            b = *get(c, w[5]);
            d = result(c, w[2], n);
            for (k = 0; k < n; k++)
               d->r[k] = dxil_select(m, comp(&t, k), comp(&a, k), comp(&b, k));
            break;
         case 170: compare(c, w, DXIL_ICMP_EQ); break;
         case 171: compare(c, w, DXIL_ICMP_NE); break;
         case 173: compare(c, w, DXIL_ICMP_SGT); break;
         case 175: compare(c, w, DXIL_ICMP_SGE); break;
         case 177: compare(c, w, DXIL_ICMP_SLT); break;
         case 179: compare(c, w, DXIL_ICMP_SLE); break;
         case 180: compare(c, w, DXIL_FCMP_OEQ); break;
         case 183: compare(c, w, DXIL_FCMP_UNE); break;
         case 184: compare(c, w, DXIL_FCMP_OLT); break;
         case 186: compare(c, w, DXIL_FCMP_OGT); break;
         case 188: compare(c, w, DXIL_FCMP_OLE); break;
         case 190: compare(c, w, DXIL_FCMP_OGE); break;
         case 195: binary(c, w, DXIL_ASHR); break;
         case 207: unary(c, w, 3, DXIL_OP_DERIV_COARSE_X); break;
         case 208: unary(c, w, 3, DXIL_OP_DERIV_COARSE_Y); break;
         case 209: /* OpFwidth: |ddx| + |ddy| */
            a = *get(c, w[3]);
            d = result(c, w[2], n);
            for (k = 0; k < n; k++)
               d->r[k] = dxil_binop(m, DXIL_ADD | DXIL_FAST,
                     call1(c, DXIL_FN_UNARY_F, DXIL_OP_FABS, call1(c, DXIL_FN_UNARY_F, DXIL_OP_DERIV_COARSE_X, comp(&a, k))),
                     call1(c, DXIL_FN_UNARY_F, DXIL_OP_FABS, call1(c, DXIL_FN_UNARY_F, DXIL_OP_DERIV_COARSE_Y, comp(&a, k))));
            break;
         case 12: /* OpExtInst */
            if (w[3] != c->p.glsl)
               DXL_FAIL(c);
            else
               ext_inst(c, w);
            break;
         default:
            DXL_FAIL(c);
            break;
      }
   }
}

int dxil_from_spirv(void *scratch, const uint32_t *spv, unsigned words,
      const dx_bindings *b, dx_blob *out)
{
   dxl_ctx *c = (dxl_ctx*)scratch;
   dxil_module *m = DXL_MODULE(c);

   memset(c, 0, offsetof(dxl_ctx, p));
   c->b = b;
   /* (interlock is refused by the parser: D3D has none) */
   if (spvp_parse(&c->p, spv, words) || (c->p.stage != 0 && c->p.stage != 4))
   {
      DXL_FAIL(c);
      return -1;
   }
   memset(c->val, 0, c->p.bound * sizeof(c->val[0]));
   memset(c->ptr, 0, c->p.bound * sizeof(c->ptr[0]));
   memset(c->var_slot, 0, c->p.bound * sizeof(c->var_slot[0]));
   memset(c->var_array, 0, c->p.bound * sizeof(c->var_array[0]));
   memset(c->block_of, 0, c->p.bound * sizeof(c->block_of[0]));
   memset(c->loaded_var, 0, c->p.bound * sizeof(c->loaded_var[0]));
   memset(c->sig_id, 0, c->p.bound * sizeof(c->sig_id[0]));
   dxil_begin(m, c->p.stage);
   scan(c);
   signatures(c);
   if (!c->failed)
      translate(c);
   if (c->failed)
      return -1;
   if (dxil_finish(m, out))
   {
      DXL_FAIL(c);
      return -1;
   }
   return 0;
}
