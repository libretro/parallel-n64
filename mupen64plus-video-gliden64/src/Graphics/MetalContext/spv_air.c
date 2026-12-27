/* vk_spirv.c's SPIR-V as a Metal library, through air_writer.c. C89.
 *
 * Each SPIR-V value is up to four scalar values, and an extract, a shuffle
 * or a spread only names other ones; vectors are made where Metal's
 * functions, the results and the local arrays take them. SPIR-V's locals
 * and outputs are not memory here: what each holds is followed through the
 * selections, the only control flow there is, and where the two arms of
 * one leave different values the block after them takes one or the other (a
 * phi). Only a local array, indexed by a value, is on the stack. A row of a
 * uniform buffer is loaded once where it is first read, for what comes
 * after in that block and those inside it.
 *
 * No arithmetic is fused or reordered: the generic shader and a combiner's
 * own must give the same, bit for bit. */

#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#include "vk_shaders.h"
#include "../D3DContext/spv_parse.h"
#include "spv_air.h"

#define SPA_MAX_SLOTS  1024    /* scalars the locals and outputs hold */
#define SPA_MAX_NEST   24      /* selections inside each other */
#define SPA_ROW_CACHE  256
#define SPA_MAX_UNITS  16
#define SPA_MAX_PIXELS 3       /* colour attachments, the first not one read */

enum { SPA_NONE = 0, SPA_VALUE, SPA_IMAGE, SPA_PIXEL };

typedef struct spa_val
{
   air_ref r[4];
   uint8_t n;
   uint8_t kind;
   uint8_t binding;   /* SPA_IMAGE; SPA_PIXEL: the colour attachment */
} spa_val;

typedef struct spa_ptr
{
   uint32_t var;
   uint32_t idx[2];
   uint8_t  count;
} spa_ptr;

/* a selection being written */
typedef struct spa_nest
{
   uint32_t merge;
   unsigned rows;               /* cached before it */
   unsigned arms;               /* ended so far */
   unsigned block[2];           /* and the block each ended with */
   air_ref  before[SPA_MAX_SLOTS], after[SPA_MAX_SLOTS]; /* at its start; after its first arm */
} spa_nest;

typedef struct spa_ctx
{
   int      refused_at;   /* the line that refused, for the tests */
   int      failed;
   int      started;      /* the first block's top is written */
   int      killed;       /* the label next is of what follows a discard */
   uint32_t merge;        /* the next branch's, of its selection */
   unsigned block;        /* being written */
   unsigned n_slots;
   unsigned n_nest;
   unsigned n_rows;
   uint32_t used, sampled; /* bindings: images read, those with their sampler */
   uint32_t is_uint, is_ms;
   uint32_t pixel_var[SPA_MAX_PIXELS]; /* the storage image each colour attachment above 0 is */
   int      pixel_written[SPA_MAX_PIXELS];
   air_ref  pixel[SPA_MAX_PIXELS];
   int      buffers[4];
   air_ref  buffer[4], texture[SPA_MAX_UNITS], sampler[SPA_MAX_UNITS];
   uint8_t  slot_type[SPA_MAX_SLOTS];
   uint32_t slot_var[SPA_MAX_SLOTS];
   air_ref  now[SPA_MAX_SLOTS];
   struct { air_ref row, whole, comp[4]; uint8_t buffer; } rows[SPA_ROW_CACHE];
   spa_nest nest[SPA_MAX_NEST];
   /* what is above is zeroed as far as it is counted, and by what the
    * module has of them the arrays by id */
   spvp_module p;
   spa_val  val[SPVP_MAX_IDS];
   spa_ptr  ptr[SPVP_MAX_IDS];
   uint16_t slot[SPVP_MAX_IDS];       /* a variable's first, plus one */
   uint16_t array[SPVP_MAX_IDS];      /* a local array's type */
   air_ref  array_at[SPVP_MAX_IDS];
   uint16_t block_of[SPVP_MAX_IDS];   /* a label's block */
   uint16_t image_var[SPVP_MAX_IDS];  /* the image variable a value was loaded from */
   uint32_t last_read[SPVP_MAX_IDS];  /* a variable's: where in the module */
} spa_ctx;

/* the module follows the context in the scratch memory */
#define SPA_ROOM     ((sizeof(spa_ctx) + 15) & ~(size_t)15)
#define SPA_MODULE(c) ((air_module*)(void*)((uint8_t*)(c) + SPA_ROOM))

size_t air_scratch_size(void) { return SPA_ROOM + air_module_size(); }

int air_refused_at(const void *scratch)
{
   const spa_ctx *c = (const spa_ctx*)scratch;
   return c->refused_at ? c->refused_at : -c->p.refused_at;
}

#define SPA_FAIL(c) do { (c)->failed = 1; if (!(c)->refused_at) (c)->refused_at = __LINE__; } while (0)

static unsigned storage(const spa_ctx *c, uint32_t var) { return c->p.ids[var].a; }

/* The colour attachment a storage image is; 0: @var is none */
static unsigned pixel_of(const spa_ctx *c, uint32_t var)
{
   const spvp_id *type = &c->p.ids[spvp_pointee(&c->p, var)];
   if (storage(c, var) != SPVP_SC_UNIFORM_CONSTANT || type->kind != SPVP_TYPE_IMAGE || type->c != 2)
      return 0;
   return c->p.deco[var].binding == VKR_BIND_DEPTH_Z ? 1 : c->p.deco[var].binding == VKR_BIND_DEPTH_DZ ? 2 : 0;
}

static int builtin(const spa_ctx *c, uint32_t var)
{
   return (c->p.ids[var].flags & SPVP_F_HAS_BUILTIN) ? (int)c->p.deco[var].builtin : -1;
}

static unsigned scalar_type(unsigned scalar)
{
   return scalar == SPVP_FLOAT ? AIR_T_F1 : scalar == SPVP_BOOL ? AIR_T_I1 : AIR_T_I32;
}

static unsigned vector_type(unsigned scalar, unsigned comps)
{
   return scalar_type(scalar) + comps - 1;
}

/* ---- values ---- */

static air_ref const_bits(spa_ctx *c, const spvp_id *k)
{
   air_module *m = SPA_MODULE(c);
   return k->scalar == SPVP_FLOAT ? air_f32(m, k->a) : air_i32(m, (int32_t)k->a);
}

static const spa_val *get(spa_ctx *c, uint32_t id)
{
   const spvp_id *s = &c->p.ids[id];
   spa_val *v = &c->val[id];
   if (v->kind != SPA_NONE)
      return v;
   v->kind = SPA_VALUE;
   v->n    = 1;
   if (s->kind == SPVP_CONSTANT)
      v->r[0] = const_bits(c, s);
   else if (s->kind == SPVP_CONSTANT_COMPOSITE)
   {
      const uint32_t *w = c->p.w + s->first_word;
      unsigned k;
      v->n = s->comps;
      for (k = 0; k < s->comps && k < 4; k++)
         v->r[k] = const_bits(c, &c->p.ids[w[3 + k]]);
   }
   else
      SPA_FAIL(c);
   return v;
}

/* component k of a value; a scalar is every component */
static air_ref comp(const spa_val *v, unsigned k)
{
   return v->r[k < v->n ? k : (unsigned)(v->n ? v->n - 1 : 0)];
}

static spa_val *result(spa_ctx *c, uint32_t id, unsigned n)
{
   spa_val *v = &c->val[id];
   v->kind = SPA_VALUE;
   v->n    = (uint8_t)n;
   return v;
}

static air_ref call1(spa_ctx *c, unsigned fn, air_ref a) { return air_call(SPA_MODULE(c), fn, &a, 1); }

static air_ref call2(spa_ctx *c, unsigned fn, air_ref a, air_ref b)
{
   air_ref args[2];
   args[0] = a;
   args[1] = b;
   return air_call(SPA_MODULE(c), fn, args, 2);
}

/* a vector of the first @n components of @v */
static air_ref vector(spa_ctx *c, unsigned type, const spa_val *v, unsigned n)
{
   air_module *m = SPA_MODULE(c);
   air_ref whole = air_undef(m, type);
   unsigned k;
   if (n == 1)
      return v->r[0];
   for (k = 0; k < n; k++)
      whole = air_insert(m, whole, comp(v, k), k);
   return whole;
}

static void spread(spa_ctx *c, spa_val *d, air_ref whole, unsigned n)
{
   air_module *m = SPA_MODULE(c);
   unsigned k;
   if (n == 1)
      d->r[0] = whole;
   else
      for (k = 0; k < n && k < 4; k++)
         d->r[k] = air_extract(m, whole, k);
}

/* ---- before the code ---- */

/* the buffer and the byte in it a chain into a block reaches */
static int block_member(spa_ctx *c, const spa_ptr *pt, unsigned *buffer, uint32_t *offset, uint32_t *stride)
{
   const uint32_t var = pt->var;
   const spvp_struct_info *s = spvp_struct(&c->p, spvp_pointee(&c->p, var));
   uint32_t member;
   if (!s || !pt->count || c->p.ids[pt->idx[0]].kind != SPVP_CONSTANT)
      return -1;
   member = c->p.ids[pt->idx[0]].a;
   if (member >= s->count)
      return -1;
   if (storage(c, var) == SPVP_SC_PUSH_CONSTANT)
      *buffer = AIR_BUFFER_PUSH;
   else if (c->p.deco[var].binding == VKR_BIND_VALUES)
      *buffer = AIR_BUFFER_VALUES;
   else
      return -1;
   *offset = s->offset[member];
   *stride = c->p.ids[s->member_type[member]].kind == SPVP_TYPE_ARRAY
      ? c->p.deco[s->member_type[member]].array_stride : 0;
   return 0;
}

/* What the function uses, before any of it is written: the blocks its
 * labels are, where each variable is last read, and the resources, which
 * are the function's arguments. */
static void scan(spa_ctx *c)
{
   const uint32_t *words = c->p.w;
   unsigned at, blocks = 0, killed = 0;

   for (at = c->p.code_begin; at < c->p.code_end; at += words[at] >> 16)
   {
      const uint32_t *w = words + at;
      const unsigned len = words[at] >> 16, op = words[at] & 0xffffu;
      if (!len)
         break;
      switch (op)
      {
         case 248: /* OpLabel: after a discard, more of the same block */
            if (!killed)
               c->block_of[w[1]] = (uint16_t)blocks++;
            killed = 0;
            break;
         case 252: /* OpKill */
            killed = 1;
            break;
         case 61: /* OpLoad */
            c->last_read[w[3]] = at;
            if (c->p.ids[w[3]].kind == SPVP_VARIABLE && storage(c, w[3]) == SPVP_SC_UNIFORM_CONSTANT)
            {
               const uint32_t binding = c->p.deco[w[3]].binding;
               const uint32_t type = spvp_pointee(&c->p, w[3]);
               const unsigned pixel = pixel_of(c, w[3]);
               if (pixel)
               {
                  c->pixel_var[pixel] = w[3];
                  c->image_var[w[2]] = (uint16_t)w[3];
                  break;
               }
               if (binding < 1 || binding > SPA_MAX_UNITS || c->p.ids[type].kind != SPVP_TYPE_SAMPLED_IMAGE)
               {
                  SPA_FAIL(c);
                  break;
               }
               c->image_var[w[2]] = (uint16_t)w[3];
               c->used |= 1u << (binding - 1);
               if (c->p.ids[c->p.ids[type].a].scalar == SPVP_UINT)
                  c->is_uint |= 1u << (binding - 1);
               if (c->p.ids[c->p.ids[type].a].b)
                  c->is_ms |= 1u << (binding - 1);
            }
            break;
         case 87: /* OpImageSampleImplicitLod */
         case 88: /* OpImageSampleExplicitLod */
            if (c->image_var[w[3]])
               c->sampled |= 1u << (c->p.deco[c->image_var[w[3]]].binding - 1);
            break;
         case 99: /* OpImageWrite */
            c->pixel_written[c->image_var[w[1]] ? pixel_of(c, c->image_var[w[1]]) : 0] = 1;
            break;
         case 65: /* OpAccessChain */
            if (c->p.ids[w[3]].kind == SPVP_VARIABLE
                  && (storage(c, w[3]) == SPVP_SC_UNIFORM || storage(c, w[3]) == SPVP_SC_PUSH_CONSTANT))
            {
               spa_ptr pt;
               unsigned buffer;
               uint32_t offset, stride;
               pt.var = w[3];
               pt.count = (uint8_t)(len - 4);
               pt.idx[0] = len > 4 ? w[4] : 0;
               pt.idx[1] = 0;
               if (block_member(c, &pt, &buffer, &offset, &stride))
                  SPA_FAIL(c);
               else
                  c->buffers[buffer] = 1;
            }
            break;
         default:
            break;
      }
   }
}

/* the variable of storage class @sc at @location, or with @built_in; 0 none */
static uint32_t variable(const spa_ctx *c, unsigned sc, int built_in, unsigned location)
{
   unsigned i;
   for (i = 0; i < c->p.n_vars; i++)
   {
      const uint32_t v = c->p.vars[i];
      if (storage(c, v) == sc && builtin(c, v) == built_in && (built_in >= 0 || c->p.deco[v].location == location))
         return v;
   }
   return 0;
}

#define SPA_LOCATIONS 16

/* The arguments, in air_writer.h's order. */
static void arguments(spa_ctx *c)
{
   air_module *m = SPA_MODULE(c);
   air_ref whole[SPA_LOCATIONS + 1];
   uint32_t var[SPA_LOCATIONS + 1];
   unsigned i, n = 0;

   for (i = 0; i < c->p.n_vars; i++)
      if (storage(c, c->p.vars[i]) == SPVP_SC_INPUT && builtin(c, c->p.vars[i]) < 0
            && c->p.deco[c->p.vars[i]].location >= SPA_LOCATIONS)
         SPA_FAIL(c);
   for (i = 0; i < SPA_LOCATIONS; i++)
   {
      const uint32_t v = variable(c, SPVP_SC_INPUT, -1, i);
      const spvp_id *s = &c->p.ids[v];
      if (!v)
         continue;
      var[n] = v;
      if (c->p.stage == 0)
         whole[n++] = air_attribute(m, vector_type(s->scalar, s->comps), i);
      else
         whole[n++] = air_varying(m, vector_type(s->scalar, s->comps), i,
               (s->flags & SPVP_F_FLAT) || s->scalar != SPVP_FLOAT ? AIR_FLAT
               : (s->flags & SPVP_F_NOPERSPECTIVE) ? AIR_LINEAR : AIR_SMOOTH);
   }
   if ((var[n] = variable(c, SPVP_SC_INPUT, SPVP_BI_FRAG_COORD, 0)) != 0)
      whole[n++] = air_frag_coord(m);
   for (i = 1; i < SPA_MAX_PIXELS; i++)
      if (c->pixel_var[i])
         c->pixel[i] = air_color(m, i);
   for (i = AIR_BUFFER_VALUES; i <= AIR_BUFFER_FLIP; i++)
      if (c->buffers[i])
         c->buffer[i] = air_buffer(m, i);
   for (i = 0; i < SPA_MAX_UNITS; i++)
      if ((c->used >> i) & 1u)
         c->texture[i] = air_texture(m, i, (c->is_ms >> i) & 1u, (c->is_uint >> i) & 1u);
   for (i = 0; i < SPA_MAX_UNITS; i++)
      if ((c->sampled >> i) & 1u)
         c->sampler[i] = air_sampler(m, i);
   /* what is of the inputs is taken apart once, where all can read it */
   for (i = 0; i < n; i++)
      spread(c, result(c, var[i], c->p.ids[var[i]].comps), whole[i], c->p.ids[var[i]].comps);
}

/* The results, in their order, and a slot for each local and output. */
static void results(spa_ctx *c)
{
   air_module *m = SPA_MODULE(c);
   unsigned i, k;
   uint32_t v, id;

   if (c->p.stage == 0)
      air_out_position(m);
   for (i = 0; i < SPA_LOCATIONS; i++)
      if ((v = variable(c, SPVP_SC_OUTPUT, -1, i)) != 0)
      {
         if (c->p.stage == 0)
            air_out_varying(m, vector_type(c->p.ids[v].scalar, c->p.ids[v].comps), i);
         else
            air_out_color(m, vector_type(c->p.ids[v].scalar, c->p.ids[v].comps), i);
      }
   for (i = 1; i < SPA_MAX_PIXELS; i++)
      if (c->pixel_written[i])
      {
         if (variable(c, SPVP_SC_OUTPUT, -1, i))
            SPA_FAIL(c);
         air_out_color(m, AIR_T_F4, i);
      }
   if (variable(c, SPVP_SC_OUTPUT, SPVP_BI_CLIP_DISTANCE, 0))
      air_out_clip_distance(m);
   if (variable(c, SPVP_SC_OUTPUT, SPVP_BI_FRAG_DEPTH, 0))
      air_out_depth(m);

   for (id = 1; id < c->p.bound; id++)
   {
      const spvp_id *s = &c->p.ids[id];
      uint32_t pointee;
      unsigned comps = s->comps, scalar = s->scalar;
      if (s->kind != SPVP_VARIABLE || (s->a != SPVP_SC_FUNCTION && s->a != SPVP_SC_OUTPUT))
         continue;
      pointee = c->p.ids[s->type].a;
      if (builtin(c, id) == SPVP_BI_CLIP_DISTANCE)
      {
         /* an array of one distance */
         comps  = 1;
         scalar = SPVP_FLOAT;
      }
      else if (c->p.ids[pointee].kind == SPVP_TYPE_ARRAY)
      {
         const spvp_id *e = &c->p.ids[c->p.ids[pointee].a];
         if (s->a != SPVP_SC_FUNCTION || e->scalar == SPVP_BOOL)
         {
            SPA_FAIL(c);
            continue;
         }
         /* (three floats take the room of four) */
         c->array[id] = (uint16_t)air_array_type(m, vector_type(e->scalar, e->comps == 3 ? 4 : e->comps),
               c->p.ids[pointee].b);
         c->array_at[id] = air_alloca(m, c->array[id]);
         continue;
      }
      if (c->n_slots + comps > SPA_MAX_SLOTS)
      {
         SPA_FAIL(c);
         return;
      }
      c->slot[id] = (uint16_t)(c->n_slots + 1);
      for (k = 0; k < comps; k++)
      {
         c->slot_type[c->n_slots] = (uint8_t)scalar_type(scalar);
         c->slot_var[c->n_slots]  = id;
         c->now[c->n_slots++]     = AIR_NONE;
      }
   }
   /* and what was there, until something else is written */
   for (i = 1; i < SPA_MAX_PIXELS; i++)
      if (c->pixel_written[i])
      {
         if (c->n_slots + 4 > SPA_MAX_SLOTS)
         {
            SPA_FAIL(c);
            return;
         }
         c->slot[c->pixel_var[i]] = (uint16_t)(c->n_slots + 1);
         for (k = 0; k < 4; k++)
         {
            c->slot_type[c->n_slots] = (uint8_t)AIR_T_F1;
            c->slot_var[c->n_slots]  = c->pixel_var[i];
            c->now[c->n_slots++]     = air_extract(m, c->pixel[i], k);
         }
      }
}

/* ---- memory ---- */

static air_ref slot_value(spa_ctx *c, unsigned s)
{
   if (c->now[s] == AIR_NONE)
      c->now[s] = air_undef(SPA_MODULE(c), c->slot_type[s]);
   return c->now[s];
}

/* component @k of a buffer's row, as a float or as an integer's bits */
static air_ref row_value(spa_ctx *c, unsigned buffer, air_ref row, unsigned k, int is_int)
{
   air_module *m = SPA_MODULE(c);
   unsigned i, j;
   for (i = 0; i < c->n_rows; i++)
      if (c->rows[i].buffer == buffer && c->rows[i].row == row)
         break;
   if (i == c->n_rows)
   {
      if (i == SPA_ROW_CACHE)
      {
         const air_ref v = air_extract(m, air_row(m, c->buffer[buffer], row), k);
         return is_int ? air_cast(m, AIR_BITCAST, v, AIR_T_I32) : v;
      }
      c->rows[i].buffer = (uint8_t)buffer;
      c->rows[i].row    = row;
      c->rows[i].whole  = air_row(m, c->buffer[buffer], row);
      for (j = 0; j < 4; j++)
      {
         /* all four here, where every block that finds the row can read
          * them: what is not read is nothing */
         c->rows[i].comp[j] = air_extract(m, c->rows[i].whole, j);
      }
      c->n_rows++;
   }
   return is_int ? air_cast(m, AIR_BITCAST, c->rows[i].comp[k], AIR_T_I32) : c->rows[i].comp[k];
}

static air_ref array_element(spa_ctx *c, const spa_ptr *pt)
{
   return air_element(SPA_MODULE(c), c->array_at[pt->var], get(c, pt->idx[0])->r[0]);
}

static void load(spa_ctx *c, uint32_t id, uint32_t pointer)
{
   air_module *m = SPA_MODULE(c);
   const unsigned n = c->p.ids[id].comps;
   const spvp_id *pid = &c->p.ids[pointer];
   const spa_ptr *pt = &c->ptr[pointer];
   unsigned k, sc;
   spa_val *d;

   if (pid->kind == SPVP_VARIABLE)
   {
      sc = storage(c, pointer);
      if (sc == SPVP_SC_UNIFORM_CONSTANT)
      {
         d = &c->val[id];
         if (pixel_of(c, pointer))
         {
            d->kind = SPA_PIXEL;
            d->binding = (uint8_t)pixel_of(c, pointer);
            return;
         }
         d->kind = SPA_IMAGE;
         d->binding = (uint8_t)(c->p.deco[pointer].binding - 1);
      }
      else if (sc == SPVP_SC_INPUT)
         c->val[id] = c->val[pointer];
      else if (c->slot[pointer])
      {
         d = result(c, id, n);
         for (k = 0; k < n && k < 4; k++)
            d->r[k] = slot_value(c, c->slot[pointer] - 1u + k);
      }
      else
         SPA_FAIL(c);
      return;
   }
   if (pid->kind != SPVP_VALUE || !pt->var)
   {
      SPA_FAIL(c);
      return;
   }
   sc = storage(c, pt->var);
   if (sc == SPVP_SC_FUNCTION && c->array[pt->var])
   {
      spread(c, result(c, id, n), air_load(m, array_element(c, pt), n > 2 ? 16 : 4 * n), n);
      return;
   }
   if (sc == SPVP_SC_UNIFORM || sc == SPVP_SC_PUSH_CONSTANT)
   {
      unsigned buffer;
      uint32_t offset, stride;
      air_ref row;
      if (block_member(c, pt, &buffer, &offset, &stride))
      {
         SPA_FAIL(c);
         return;
      }
      if (pt->count == 2 && c->p.ids[pt->idx[1]].kind == SPVP_CONSTANT)
         offset += stride * c->p.ids[pt->idx[1]].a;
      if ((offset & 3) || (offset & 15) + 4 * n > 16)
      {
         SPA_FAIL(c);
         return;
      }
      row = air_i32(m, (int32_t)(offset / 16));
      if (pt->count == 2 && c->p.ids[pt->idx[1]].kind != SPVP_CONSTANT)
      {
         /* an array of rows, indexed by a value */
         if (stride != 16)
         {
            SPA_FAIL(c);
            return;
         }
         row = air_binop(m, AIR_ADD, get(c, pt->idx[1])->r[0], row);
      }
      d = result(c, id, n);
      for (k = 0; k < n && k < 4; k++)
         d->r[k] = row_value(c, buffer, row, (offset & 15) / 4 + k, c->p.ids[id].scalar != SPVP_FLOAT);
      return;
   }
   SPA_FAIL(c);
}

static void store(spa_ctx *c, uint32_t pointer, uint32_t value)
{
   const spvp_id *pid = &c->p.ids[pointer];
   const spa_val *v = get(c, value);
   const unsigned n = c->p.ids[value].comps ? c->p.ids[value].comps : v->n;
   unsigned k;

   if (pid->kind == SPVP_VARIABLE && c->slot[pointer])
   {
      for (k = 0; k < n && k < 4; k++)
         c->now[c->slot[pointer] - 1u + k] = comp(v, k);
      return;
   }
   if (pid->kind == SPVP_VALUE && c->ptr[pointer].var)
   {
      const spa_ptr *pt = &c->ptr[pointer];
      const unsigned sc = storage(c, pt->var);
      if (sc == SPVP_SC_FUNCTION && c->array[pt->var])
      {
         const unsigned type = vector_type(c->p.ids[value].scalar, n == 3 ? 4 : n);
         air_store(SPA_MODULE(c), array_element(c, pt), vector(c, type, v, n), n > 2 ? 16 : 4 * n);
         return;
      }
      if (sc == SPVP_SC_OUTPUT && builtin(c, pt->var) == SPVP_BI_CLIP_DISTANCE
            && c->p.ids[pt->idx[0]].kind == SPVP_CONSTANT && c->p.ids[pt->idx[0]].a == 0)
      {
         c->now[c->slot[pt->var] - 1u] = v->r[0];
         return;
      }
   }
   SPA_FAIL(c);
}

/* the colours a pixel is given beside its own, after @n results */
static unsigned give_pixels(spa_ctx *c, air_ref *out, unsigned n)
{
   unsigned i, k;
   for (i = 1; i < SPA_MAX_PIXELS; i++)
      if (c->pixel_written[i])
      {
         spa_val x;
         memset(&x, 0, sizeof(x));
         x.n = 4;
         for (k = 0; k < 4; k++)
            x.r[k] = slot_value(c, c->slot[c->pixel_var[i]] - 1u + k);
         out[n++] = vector(c, AIR_T_F4, &x, 4);
      }
   return n;
}

/* The function's end, its results in results()'s order. */
static void give_back(spa_ctx *c)
{
   air_module *m = SPA_MODULE(c);
   air_ref out[SPA_LOCATIONS + 3 + SPA_MAX_PIXELS];
   unsigned n = 0, i, k;
   int which;
   uint32_t v;

   for (which = -1; which < SPA_LOCATIONS + 2; which++)
   {
      spa_val x;
      unsigned comps;
      if (which == SPA_LOCATIONS)
         n = give_pixels(c, out, n);
      if (which < 0)
         v = c->p.stage == 0 ? variable(c, SPVP_SC_OUTPUT, SPVP_BI_POSITION, 0) : 0;
      else if (which < SPA_LOCATIONS)
         v = variable(c, SPVP_SC_OUTPUT, -1, (unsigned)which);
      else
         v = variable(c, SPVP_SC_OUTPUT, which == SPA_LOCATIONS ? SPVP_BI_CLIP_DISTANCE : SPVP_BI_FRAG_DEPTH, 0);
      if (!v)
         continue;
      comps = which == SPA_LOCATIONS ? 1u : c->p.ids[v].comps;
      memset(&x, 0, sizeof(x));
      x.n = (uint8_t)comps;
      for (i = c->slot[v] - 1u, k = 0; k < comps && k < 4; k++)
         x.r[k] = slot_value(c, i + k);
      if (which < 0)
         x.r[1] = air_binop(m, AIR_MUL, air_binop(m, AIR_SUB, air_f32(m, 0x80000000u), x.r[1]),
               row_value(c, AIR_BUFFER_FLIP, air_i32(m, 0), 0, 0));
      out[n++] = vector(c, which == SPA_LOCATIONS ? (unsigned)AIR_T_F1 : vector_type(c->p.ids[v].scalar, comps), &x, comps);
   }
   air_ret(m, out);
}

/* ---- selections ---- */

static void nest_begin(spa_ctx *c, air_ref cond, uint32_t yes, uint32_t no)
{
   spa_nest *t = &c->nest[c->n_nest];
   if (!c->merge || c->n_nest >= SPA_MAX_NEST)
   {
      SPA_FAIL(c);
      return;
   }
   t->merge = c->merge;
   t->rows  = c->n_rows;
   t->arms  = 0;
   memcpy(t->before, c->now, c->n_slots * sizeof(c->now[0]));
   c->merge = 0;
   c->n_nest++;
   air_br_if(SPA_MODULE(c), cond, c->block_of[yes], c->block_of[no]);
}

/* an arm's end: the other begins from what there was before, or the block
 * after takes what the two left */
static void nest_arm(spa_ctx *c, uint32_t to)
{
   spa_nest *t = &c->nest[c->n_nest ? c->n_nest - 1 : 0];
   if (!c->n_nest || t->merge != to || t->arms >= 2)
   {
      SPA_FAIL(c);
      return;
   }
   air_br(SPA_MODULE(c), c->block_of[to]);
   t->block[t->arms++] = c->block;
   if (t->arms == 1)
   {
      memcpy(t->after, c->now, c->n_slots * sizeof(c->now[0]));
      memcpy(c->now, t->before, c->n_slots * sizeof(c->now[0]));
   }
   c->n_rows = t->rows;
}

static void nest_end(spa_ctx *c, unsigned at)
{
   air_module *m = SPA_MODULE(c);
   spa_nest *t = &c->nest[--c->n_nest];
   unsigned s;
   if (t->arms != 2)
   {
      SPA_FAIL(c);
      return;
   }
   for (s = 0; s < c->n_slots; s++)
   {
      const air_ref a = t->after[s], b = c->now[s];
      const uint32_t var = c->slot_var[s];
      if (a == b)
         continue;
      if (storage(c, var) == SPVP_SC_FUNCTION && c->last_read[var] < at)
         c->now[s] = AIR_NONE;   /* (nothing reads it any more) */
      else
         c->now[s] = air_phi(m, c->slot_type[s], a == AIR_NONE ? air_undef(m, c->slot_type[s]) : a, t->block[0],
               b == AIR_NONE ? air_undef(m, c->slot_type[s]) : b, t->block[1]);
   }
}

/* ---- images ---- */

static int image_unit(spa_ctx *c, uint32_t id)
{
   const spa_val *v = &c->val[id];
   if (v->kind != SPA_IMAGE)
   {
      SPA_FAIL(c);
      return -1;
   }
   return v->binding;
}

static void sample(spa_ctx *c, uint32_t id, const uint32_t *w, int explicit_lod)
{
   air_module *m = SPA_MODULE(c);
   const int unit = image_unit(c, w[3]);
   air_ref args[7];
   if (unit < 0)
      return;
   args[0] = c->texture[unit];
   args[1] = c->sampler[unit];
   args[2] = vector(c, AIR_T_F2, get(c, w[4]), 2);
   args[3] = air_i1(m, 1);         /* (Apple's compiler has never written another) */
   args[4] = air_zero(m, AIR_T_I2);
   args[5] = air_i1(m, explicit_lod);
   args[6] = explicit_lod ? get(c, w[6])->r[0] : air_f32(m, 0);
   spread(c, result(c, id, 4), air_call(m, AIR_FN_SAMPLE, args, 7), 4);
}

static void fetch(spa_ctx *c, uint32_t id, const uint32_t *w)
{
   air_module *m = SPA_MODULE(c);
   const int unit = image_unit(c, w[3]);
   air_ref args[3];
   if (unit < 0)
      return;
   args[0] = c->texture[unit];
   args[1] = vector(c, AIR_T_I2, get(c, w[4]), 2);
   args[2] = get(c, w[6])->r[0];   /* the level, or of a multisampled image the sample */
   spread(c, result(c, id, 4), air_call(m, ((c->is_ms >> unit) & 1u) ? AIR_FN_READ_MS
            : ((c->is_uint >> unit) & 1u) ? AIR_FN_READ_UINT : AIR_FN_READ, args, 3), 4);
}

/* A storage image read or written: the pixel's own. What was written before
 * is read back. */
static void pixel_read(spa_ctx *c, uint32_t id, uint32_t image)
{
   const unsigned i = c->val[image].binding;
   spa_val *d;
   unsigned k;
   if (c->val[image].kind != SPA_PIXEL)
   {
      SPA_FAIL(c);
      return;
   }
   if (!c->pixel_written[i])
   {
      spread(c, result(c, id, 4), c->pixel[i], 4);
      return;
   }
   d = result(c, id, 4);
   for (k = 0; k < 4; k++)
      d->r[k] = slot_value(c, c->slot[c->pixel_var[i]] - 1u + k);
}

static void pixel_write(spa_ctx *c, uint32_t image, uint32_t value)
{
   const spa_val *v = get(c, value);
   unsigned k;
   if (c->val[image].kind != SPA_PIXEL)
   {
      SPA_FAIL(c);
      return;
   }
   for (k = 0; k < 4; k++)
      c->now[c->slot[c->pixel_var[c->val[image].binding]] - 1u + k] = comp(v, k);
}

static void query_size(spa_ctx *c, uint32_t id, const uint32_t *w, int with_lod)
{
   air_module *m = SPA_MODULE(c);
   const int unit = image_unit(c, w[3]);
   air_ref args[2];
   spa_val *d;
   if (unit < 0)
      return;
   if ((with_lod ? 0u : 1u) != ((c->is_ms >> unit) & 1u))
      SPA_FAIL(c);
   args[0] = c->texture[unit];
   args[1] = with_lod ? get(c, w[4])->r[0] : AIR_NONE;
   d = result(c, id, 2);
   d->r[0] = air_call(m, with_lod ? AIR_FN_WIDTH : AIR_FN_WIDTH_MS, args, with_lod ? 2 : 1);
   d->r[1] = air_call(m, with_lod ? AIR_FN_HEIGHT : AIR_FN_HEIGHT_MS, args, with_lod ? 2 : 1);
}

/* ---- arithmetic ---- */

static void binary(spa_ctx *c, const uint32_t *w, unsigned op)
{
   const unsigned n = c->p.ids[w[2]].comps;
   const spa_val a = *get(c, w[3]), b = *get(c, w[4]);
   spa_val *d = result(c, w[2], n);
   unsigned k;
   for (k = 0; k < n; k++)
      d->r[k] = air_binop(SPA_MODULE(c), op, comp(&a, k), comp(&b, k));
}

static void compare(spa_ctx *c, const uint32_t *w, unsigned predicate)
{
   const unsigned n = c->p.ids[w[2]].comps;
   const spa_val a = *get(c, w[3]), b = *get(c, w[4]);
   spa_val *d = result(c, w[2], n);
   unsigned k;
   for (k = 0; k < n; k++)
      d->r[k] = air_cmp(SPA_MODULE(c), predicate, comp(&a, k), comp(&b, k));
}

/* a float with its sign bit cleared */
static air_ref absolute(spa_ctx *c, air_ref x)
{
   air_module *m = SPA_MODULE(c);
   return air_cast(m, AIR_BITCAST, air_binop(m, AIR_AND, air_cast(m, AIR_BITCAST, x, AIR_T_I32), air_i32(m, 0x7fffffff)),
         AIR_T_F1);
}

static void ext_inst(spa_ctx *c, const uint32_t *w, unsigned len)
{
   air_module *m = SPA_MODULE(c);
   const unsigned n = c->p.ids[w[2]].comps;
   const spa_val a = *get(c, w[5]);
   spa_val b, t;
   const air_ref zero = air_f32(m, 0), one = air_f32(m, 0x3f800000u);
   spa_val *d;
   unsigned k;

   b = t = a;
   if (len > 6)
      b = *get(c, w[6]);
   if (len > 7)
      t = *get(c, w[7]);
   d = result(c, w[2], n);
   for (k = 0; k < n; k++)
   {
      const air_ref x = comp(&a, k), y = comp(&b, k), z = comp(&t, k);
      switch (w[4])
      {
         case 4:  d->r[k] = absolute(c, x); break;                     /* FAbs */
         case 6:  /* FSign */
            d->r[k] = air_select(m, air_cmp(m, AIR_FCMP_OLT, x, zero), air_f32(m, 0xbf800000u),
                  air_select(m, air_cmp(m, AIR_FCMP_OLT, zero, x), one, zero));
            break;
         case 8:  d->r[k] = call1(c, AIR_FN_FLOOR, x); break;
         case 10: d->r[k] = air_binop(m, AIR_SUB, x, call1(c, AIR_FN_FLOOR, x)); break; /* Fract */
         case 13: d->r[k] = call1(c, AIR_FN_SIN, x); break;
         case 26: d->r[k] = call2(c, AIR_FN_POW, x, y); break;
         case 30: d->r[k] = call1(c, AIR_FN_LOG2, x); break;
         case 37: d->r[k] = call2(c, AIR_FN_FMIN, x, y); break;
         case 40: d->r[k] = call2(c, AIR_FN_FMAX, x, y); break;
         case 43: d->r[k] = call2(c, AIR_FN_FMIN, call2(c, AIR_FN_FMAX, x, y), z); break; /* FClamp */
         case 46: /* FMix: a + (b - a) * t */
            d->r[k] = air_binop(m, AIR_ADD, air_binop(m, AIR_MUL, air_binop(m, AIR_SUB, y, x), z), x);
            break;
         case 48: d->r[k] = air_select(m, air_cmp(m, AIR_FCMP_OGE, y, x), one, zero); break; /* Step(edge, x) */
         default:
            SPA_FAIL(c);
            return;
      }
   }
}

/* ---- the function ---- */

static void instruction(spa_ctx *c, unsigned op, unsigned len, const uint32_t *w)
{
   air_module *m = SPA_MODULE(c);
   unsigned n = len > 2 ? c->p.ids[w[2]].comps : 0, k;
   spa_val a, b, t, *d;

   switch (op)
   {
      case 54:  /* OpFunction */
      case 59:  /* OpVariable */
         break;
      case 247: /* OpSelectionMerge */
         c->merge = w[1];
         break;
      case 249: /* OpBranch */
         nest_arm(c, w[1]);
         break;
      case 250: /* OpBranchConditional */
         nest_begin(c, get(c, w[1])->r[0], w[2], w[3]);
         break;
      case 252: /* OpKill */
         air_call(m, AIR_FN_DISCARD, NULL, 0);
         c->killed = 1;
         break;
      case 253: /* OpReturn */
         if (c->n_nest)
            SPA_FAIL(c);
         give_back(c);
         break;
      case 61: /* OpLoad */
         load(c, w[2], w[3]);
         break;
      case 62: /* OpStore */
         store(c, w[1], w[2]);
         break;
      case 65: /* OpAccessChain */
      {
         spa_ptr *pt = &c->ptr[w[2]];
         pt->var    = w[3];
         pt->count  = (uint8_t)(len - 4);
         pt->idx[0] = len > 4 ? w[4] : 0;
         pt->idx[1] = len > 5 ? w[5] : 0;
         if (len > 6)
            SPA_FAIL(c);
         break;
      }
      case 79: /* OpVectorShuffle of one vector */
         if (w[3] != w[4])
         {
            SPA_FAIL(c);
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
         memset(&t, 0, sizeof(t));
         for (part = 3; part < len; part++)
         {
            unsigned pn;
            a = *get(c, w[part]);
            pn = c->p.ids[w[part]].comps ? c->p.ids[w[part]].comps : a.n;
            for (k = 0; k < pn && first < 4; k++)
               t.r[first++] = comp(&a, k);
         }
         d = result(c, w[2], n);
         memcpy(d->r, t.r, sizeof(t.r));
         break;
      }
      case 100: /* OpImage: the same binding */
         c->val[w[2]] = c->val[w[3]];
         break;
      case 87:  sample(c, w[2], w, 0); break;
      case 88:  sample(c, w[2], w, 1); break;
      case 95:  fetch(c, w[2], w); break;
      case 98:  pixel_read(c, w[2], w[3]); break;
      case 99:  pixel_write(c, w[1], w[3]); break;
      case 103: query_size(c, w[2], w, 1); break;
      case 104: query_size(c, w[2], w, 0); break;
      case 110: /* OpConvertFToS */
      case 111: /* OpConvertSToF */
         a = *get(c, w[3]);
         d = result(c, w[2], n);
         for (k = 0; k < n; k++)
            d->r[k] = air_convert(m, op == 110 ? AIR_FN_S32_OF_F32 : AIR_FN_F32_OF_S32, comp(&a, k));
         break;
      case 124: /* OpBitcast: between the integers, the same bits */
      {
         const int to_float = c->p.ids[w[2]].scalar == SPVP_FLOAT;
         a = *get(c, w[3]);
         d = result(c, w[2], n);
         for (k = 0; k < n; k++)
            d->r[k] = to_float == (c->p.ids[w[3]].scalar == SPVP_FLOAT) ? comp(&a, k)
               : air_cast(m, AIR_BITCAST, comp(&a, k), to_float ? AIR_T_F1 : AIR_T_I32);
         break;
      }
      case 126: /* OpSNegate */
      case 127: /* OpFNegate */
         a = *get(c, w[3]);
         d = result(c, w[2], n);
         for (k = 0; k < n; k++)
            d->r[k] = air_binop(m, AIR_SUB, op == 126 ? air_i32(m, 0) : air_f32(m, 0x80000000u), comp(&a, k));
         break;
      case 128: case 129: binary(c, w, AIR_ADD); break;
      case 130: case 131: binary(c, w, AIR_SUB); break;
      case 132: case 133: binary(c, w, AIR_MUL); break;
      case 135: case 136: binary(c, w, AIR_SDIV); break; /* (of floats, fdiv) */
      case 138: binary(c, w, AIR_SREM); break;
      case 148: /* OpDot */
      {
         air_ref sum;
         a = *get(c, w[3]);
         b = *get(c, w[4]);
         sum = air_binop(m, AIR_MUL, a.r[0], b.r[0]);
         for (k = 1; k < c->p.ids[w[3]].comps && k < 4; k++)
            sum = air_binop(m, AIR_ADD, sum, air_binop(m, AIR_MUL, a.r[k], b.r[k]));
         d = result(c, w[2], 1);
         d->r[0] = sum;
         break;
      }
      case 155: /* OpAll */
         a = *get(c, w[3]);
         d = result(c, w[2], 1);
         d->r[0] = a.r[0];
         for (k = 1; k < c->p.ids[w[3]].comps && k < 4; k++)
            d->r[0] = air_binop(m, AIR_AND, d->r[0], a.r[k]);
         break;
      case 166: case 197: binary(c, w, AIR_OR); break;
      case 167: case 199: binary(c, w, AIR_AND); break;
      case 168: /* OpLogicalNot */
         a = *get(c, w[3]);
         d = result(c, w[2], n);
         for (k = 0; k < n; k++)
            d->r[k] = air_binop(m, AIR_XOR, comp(&a, k), air_i1(m, 1));
         break;
      case 169: /* OpSelect */
         t = *get(c, w[3]);
         a = *get(c, w[4]);
         b = *get(c, w[5]);
         d = result(c, w[2], n);
         for (k = 0; k < n; k++)
            d->r[k] = air_select(m, comp(&t, k), comp(&a, k), comp(&b, k));
         break;
      case 170: compare(c, w, AIR_ICMP_EQ); break;
      case 171: compare(c, w, AIR_ICMP_NE); break;
      case 173: compare(c, w, AIR_ICMP_SGT); break;
      case 175: compare(c, w, AIR_ICMP_SGE); break;
      case 177: compare(c, w, AIR_ICMP_SLT); break;
      case 179: compare(c, w, AIR_ICMP_SLE); break;
      case 180: compare(c, w, AIR_FCMP_OEQ); break;
      case 183: compare(c, w, AIR_FCMP_UNE); break;
      case 184: compare(c, w, AIR_FCMP_OLT); break;
      case 186: compare(c, w, AIR_FCMP_OGT); break;
      case 188: compare(c, w, AIR_FCMP_OLE); break;
      case 190: compare(c, w, AIR_FCMP_OGE); break;
      case 195: binary(c, w, AIR_ASHR); break;
      case 207: /* OpDPdx */
      case 208: /* OpDPdy */
      case 209: /* OpFwidth: |ddx| + |ddy| */
         a = *get(c, w[3]);
         d = result(c, w[2], n);
         for (k = 0; k < n; k++)
         {
            const air_ref x = comp(&a, k);
            d->r[k] = op == 207 ? call1(c, AIR_FN_DFDX, x) : op == 208 ? call1(c, AIR_FN_DFDY, x)
               : air_binop(m, AIR_ADD, absolute(c, call1(c, AIR_FN_DFDX, x)), absolute(c, call1(c, AIR_FN_DFDY, x)));
         }
         break;
      case 12: /* OpExtInst */
         if (w[3] != c->p.glsl)
            SPA_FAIL(c);
         else
            ext_inst(c, w, len);
         break;
      default:
         SPA_FAIL(c);
         break;
   }
}

int air_from_spirv(void *scratch, const uint32_t *spv, unsigned words, int system, air_blob *out)
{
   spa_ctx *c = (spa_ctx*)scratch;
   air_module *m = SPA_MODULE(c);
   unsigned at;

   memset(c, 0, offsetof(spa_ctx, slot_type));
   /* (interlock is refused by the parser) */
   if (spvp_parse(&c->p, spv, words) || (c->p.stage != 0 && c->p.stage != 4))
   {
      SPA_FAIL(c);
      return -1;
   }
#define CLEAR(what) memset(c->what, 0, c->p.bound * sizeof(c->what[0]))
   CLEAR(val);
   CLEAR(ptr);
   CLEAR(slot);
   CLEAR(array);
   CLEAR(block_of);
   CLEAR(image_var);
   CLEAR(last_read);
#undef CLEAR
   air_begin(m, c->p.stage, system);
   scan(c);
   /* the flip of the position */
   if (c->p.stage == 0)
   {
      if (!variable(c, SPVP_SC_OUTPUT, SPVP_BI_POSITION, 0))
         SPA_FAIL(c);
      c->buffers[AIR_BUFFER_FLIP] = 1;
   }

   for (at = c->p.code_begin; at < c->p.code_end && !c->failed; at += spv[at] >> 16)
   {
      const uint32_t *w = spv + at;
      if ((w[0] & 0xffffu) != 248) /* OpLabel */
         instruction(c, w[0] & 0xffffu, w[0] >> 16, w);
      else if (c->killed)
         c->killed = 0; /* the block goes on */
      else
      {
         c->block = c->block_of[w[1]];
         if (!c->started)
         {
            c->started = 1;
            arguments(c);
            results(c);
         }
         else if (c->n_nest && c->nest[c->n_nest - 1].merge == w[1])
            nest_end(c, at);
      }
   }
   if (c->failed)
      return -1;
   if (air_finish(m, out))
   {
      SPA_FAIL(c);
      return -1;
   }
   return 0;
}
