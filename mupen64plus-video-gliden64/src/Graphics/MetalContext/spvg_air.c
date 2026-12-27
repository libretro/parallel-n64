/* SPIR-V of one function in SSA form to AIR (spvg_air.h). C89.
 *
 * As in spvg_dxil.c a SPIR-V value is its scalars, flattened in order, in
 * one pool: a constant's are its bits, anything else's the AIR values made
 * for it. Apple's compilers take scalars as well as vectors, and their GPUs
 * have only the former.
 *
 * A pointer is a variable, a place in it and the type there. The place is
 * in 32-bit words for a buffer (the offsets and strides the module declares)
 * and in scalars for a local variable, which is an array of i32 on the
 * stack whatever its type: a float or a bool is converted as it is loaded
 * and stored. An index that is no constant adds to the place at run time.
 *
 * An integer shifted by more than it has bits is undefined in LLVM as in
 * SPIR-V, but Metal's own language takes the low five bits, as every GPU
 * and D3D do, so this says so. */

#include <stdlib.h>
#include <string.h>

#include "spvg_air.h"
#include "../D3DContext/spvg_module.h"

#define SPVG_MODULE(c) ((air_module*)(void*)((uint8_t*)(c) + sizeof(spvg_ctx)))

size_t spvg_air_scratch_size(void) { return sizeof(spvg_ctx) + air_module_size(); }

int spvg_air_refused_at(const void *scratch, unsigned *opcode)
{
   const spvg_ctx *c = (const spvg_ctx*)scratch;
   if (opcode)
      *opcode = c->refused_op;
   return c->refused_at;
}

static unsigned air_type_of(unsigned cls)
{
   return cls == SPVG_C_BOOL ? AIR_T_I1 : cls == SPVG_C_FLOAT ? AIR_T_F1 : AIR_T_I32;
}

/* scalar @k of a value or a constant */
static air_ref val(spvg_ctx *c, uint32_t id, unsigned k)
{
   air_module *m = SPVG_MODULE(c);
   const spvg_id *e = id_of(c, id);
   if (e->kind == SPVG_K_CONST)
   {
      const unsigned cls = scalar_at(c, e->type, k, NULL);
      const uint32_t bits = c->pool[e->a + k];
      if (cls == SPVG_C_BOOL)
         return air_i1(m, bits != 0);
      if (cls == SPVG_C_FLOAT)
         return air_f32(m, bits);
      return air_i32(m, (int32_t)bits);
   }
   if (e->kind != SPVG_K_VALUE || k >= type_of(c, e->type)->scalars)
   {
      SPVG_REFUSE(c);
      return air_i32(m, 0);
   }
   return c->pool[e->a + k];
}

/* an operand's scalar for a result's @k: its own, or the one that every
 * component takes */
static air_ref operand(spvg_ctx *c, uint32_t id, unsigned k)
{
   const spvg_id *e = id_of(c, id);
   return val(c, id, type_of(c, e->type)->scalars > 1 ? k : 0);
}

/* and whether that is a constant, and which */
static int constant_operand(spvg_ctx *c, uint32_t id, unsigned k, uint32_t *bits)
{
   const spvg_id *e = id_of(c, id);
   if (e->kind != SPVG_K_CONST)
      return 0;
   *bits = c->pool[e->a + (type_of(c, e->type)->scalars > 1 ? k : 0)];
   return 1;
}

static air_ref vector_of(spvg_ctx *c, unsigned type, unsigned n, const air_ref *scalars)
{
   air_module *m = SPVG_MODULE(c);
   air_ref v;
   unsigned i;
   if (n == 1)
      return scalars[0];
   v = air_undef(m, type);
   for (i = 0; i < n; i++)
      v = air_insert(m, v, scalars[i], i);
   return v;
}

/* ---- what the function takes and gives ---- */

static int is_buffer(spvg_ctx *c, unsigned var)
{
   const unsigned sc = id_of(c, c->vars[var].id)->sc;
   return sc == SPVG_SC_STORAGE_BUFFER || sc == SPVG_SC_UNIFORM;
}

/* a buffer's binding is written to where a pointer into one of its
 * variables is stored through, or an atomic's */
static void find_written(spvg_ctx *c, uint8_t *written)
{
   unsigned at, i, j;
   for (at = c->code_begin; at < c->code_end; at += c->w[at] >> 16)
   {
      const uint32_t *w = &c->w[at];
      const unsigned op = w[0] & 0xffffu;
      uint32_t through = 0;
      if (op == 65 || op == 66)
      {
         /* (which variable an access chain is into: its .n, plus one) */
         const spvg_id *base = id_of(c, w[3]);
         id_of(c, w[2])->n = base->kind == SPVG_K_VAR ? base->a + 1 : base->n;
      }
      else if (op == 62)
         through = w[1];
      else if (op == 229 || op == 234 || op == 240 || op == 241 || op == 242)
         through = w[3];
      if (through)
      {
         const spvg_id *p = id_of(c, through);
         const uint32_t var = p->kind == SPVG_K_VAR ? p->a + 1 : p->kind == SPVG_K_NONE ? p->n : 0;
         if (var && is_buffer(c, var - 1))
            written[var - 1] = 1;
      }
   }
   for (i = 0; i < c->n_vars; i++)
      for (j = 0; j < c->n_vars; j++)
         if (written[j] && is_buffer(c, i) && c->deco[c->vars[i].id].set == c->deco[c->vars[j].id].set
               && c->deco[c->vars[i].id].binding == c->deco[c->vars[j].id].binding)
            written[i] = 1;
}

static void give_place(spvg_ctx *c, spvg_air_info *info, unsigned set, unsigned binding, unsigned kind, unsigned index,
      int is_written)
{
   spvg_air_place *p;
   if (info->n_places >= SPVG_AIR_MAX_PLACES)
   {
      SPVG_REFUSE(c);
      return;
   }
   p = &info->places[info->n_places++];
   p->set = (uint16_t)set;
   p->binding = (uint16_t)binding;
   p->kind = (uint8_t)kind;
   p->index = (uint8_t)index;
   p->is_written = (uint8_t)is_written;
}

/* whether variable @a comes before @b in Metal's rows */
static int comes_before(const spvg_ctx *c, unsigned a, unsigned b)
{
   const spvg_deco *x = &c->deco[c->vars[a].id], *y = &c->deco[c->vars[b].id];
   if (x->set != y->set)
      return x->set < y->set;
   if (x->binding != y->binding)
      return x->binding < y->binding;
   return a < b;
}

static void declare_input(spvg_ctx *c, spvg_var *v, const spvg_deco *d)
{
   air_module *m = SPVG_MODULE(c);
   const spvg_id *t = type_of(c, v->type);
   const unsigned n = t->scalars;
   air_ref all;
   unsigned k;
   if (d->flags & 4)
   {
      if (c->stage == 5 && (d->builtin == 28 || d->builtin == 26 || d->builtin == 27) && n == 3)
         all = air_thread(m, d->builtin == 28 ? AIR_THREAD_IN_GRID : d->builtin == 26 ? AIR_THREADGROUP_IN_GRID
               : AIR_THREAD_IN_THREADGROUP);
      else if (c->stage == 5 && d->builtin == 29 && n == 1)
         all = air_thread(m, AIR_THREAD_INDEX_IN_THREADGROUP);
      else if (c->stage == 0 && d->builtin == 42 && n == 1)
         all = air_vertex_id(m);
      else if (c->stage == 4 && d->builtin == 15 && n == 4)
         all = air_frag_coord(m);
      else
      {
         SPVG_REFUSE(c);
         return;
      }
   }
   else if ((d->flags & 64) && t->scalar == SPVG_C_FLOAT && n >= 1 && n <= 4 && c->stage != 5
         && (t->tkind == SPVG_T_FLOAT || t->tkind == SPVG_T_VECTOR))
      all = c->stage == 0 ? air_attribute(m, AIR_T_F1 + n - 1, d->location)
         : air_varying(m, AIR_T_F1 + n - 1, d->location, (d->flags & 128) ? AIR_FLAT : AIR_SMOOTH);
   else
   {
      SPVG_REFUSE(c);
      return;
   }
   v->what = SPVG_V_INPUT;
   v->handle = all;
   v->array_type = pool_take(c, n); /* its scalars, once there are instructions */
   for (k = 0; k < n && SPVG_OK(c); k++)
      c->pool[v->array_type + k] = AIR_NONE;
}

static void declare_output(spvg_ctx *c, spvg_var *v, const spvg_deco *d)
{
   air_module *m = SPVG_MODULE(c);
   const spvg_id *t = type_of(c, v->type);
   const unsigned n = t->scalars;
   v->what = SPVG_V_LOCAL;
   v->is_float = t->scalar == SPVG_C_FLOAT;
   if (c->stage == 0 && t->tkind == SPVG_T_STRUCT && v->type < SPVG_MAX_IDS && (c->deco[v->type].flags & 32) && n >= 4)
   {
      v->output = SPVG_OUT_POSITION;
      v->element = (uint8_t)air_out_position(m);
   }
   else if ((d->flags & 64) && n >= 1 && n <= 4 && (t->tkind == SPVG_T_VECTOR || t->tkind == SPVG_T_FLOAT)
         && (v->is_float || (c->stage == 4 && t->scalar == SPVG_C_UINT && n == 4)))
   {
      v->output = SPVG_OUT_ELEMENT;
      v->element = (uint8_t)(c->stage == 0 ? air_out_varying(m, AIR_T_F1 + n - 1, d->location)
         : v->is_float ? air_out_color(m, AIR_T_F1 + n - 1, d->location) : air_out_color_uint(m, d->location));
   }
   else
      SPVG_REFUSE(c);
}

/* The function's arguments and results, in the order Metal's compiler has
 * them, then the first block's top. */
static void declare(spvg_ctx *c, spvg_air_info *info)
{
   air_module *m = SPVG_MODULE(c);
   uint8_t written[SPVG_MAX_VARS], order[SPVG_MAX_VARS];
   unsigned n_bound = 0, n_buffers = 0, n_textures = 0, n_samplers = 0, i, k;
   int pass;

   memset(written, 0, sizeof(written));
   find_written(c, written);
   /* (the position first of a vertex function's results) */
   for (pass = 0; pass < 2; pass++)
      for (i = 0; i < c->n_vars && SPVG_OK(c); i++)
      {
         spvg_var *v = &c->vars[i];
         const unsigned sc = id_of(c, v->id)->sc;
         const int is_position = v->type < SPVG_MAX_IDS && (c->deco[v->type].flags & 32);
         if (sc == SPVG_SC_OUTPUT && c->stage != 5 && is_position == !pass)
            declare_output(c, v, &c->deco[v->id]);
         else if (sc == SPVG_SC_INPUT && !pass)
            declare_input(c, v, &c->deco[v->id]);
      }
   for (i = 0; i < c->n_vars; i++)
   {
      const unsigned sc = id_of(c, c->vars[i].id)->sc;
      if (sc != SPVG_SC_STORAGE_BUFFER && sc != SPVG_SC_UNIFORM && sc != SPVG_SC_UNIFORM_CONSTANT)
         continue;
      for (k = n_bound++; k > 0 && comes_before(c, i, order[k - 1]); k--)
         order[k] = order[k - 1];
      order[k] = (uint8_t)i;
   }

   /* the buffers */
   for (k = 0; k < n_bound && SPVG_OK(c); k++)
   {
      spvg_var *v = &c->vars[order[k]];
      const spvg_deco *d = &c->deco[v->id];
      const spvg_id *t = type_of(c, v->type);
      const unsigned sc = id_of(c, v->id)->sc;
      const int is_storage = sc == SPVG_SC_STORAGE_BUFFER
         || (sc == SPVG_SC_UNIFORM && v->type < SPVG_MAX_IDS && (c->deco[v->type].flags & 16));
      if (sc == SPVG_SC_UNIFORM_CONSTANT)
      {
         if ((t->tkind == SPVG_T_IMAGE || t->tkind == SPVG_T_SAMPLED_IMAGE) && (t->b & 0xffu) == 5 && t->b >> 8 == 1
               && t->scalar != SPVG_C_FLOAT)
         {
            v->what = SPVG_V_IMAGE;
            v->shape = 10;
            v->handle = air_words(m, n_buffers, AIR_WORDS_READ);
            give_place(c, info, d->set, d->binding, SPVG_AIR_TEXELS, n_buffers++, 0);
         }
         continue;
      }
      v->what = is_storage ? SPVG_V_RAW_BUFFER : SPVG_V_CBUFFER;
      if (k)
      {
         /* a buffer the module declares twice, as two types: one argument */
         const spvg_var *before = &c->vars[order[k - 1]];
         const spvg_deco *b = &c->deco[before->id];
         if (b->set == d->set && b->binding == d->binding)
         {
            if (before->what != v->what)
               SPVG_REFUSE(c);
            v->handle = before->handle;
            continue;
         }
      }
      v->handle = air_words(m, n_buffers, !is_storage ? AIR_WORDS_CONSTANT : written[order[k]] ? AIR_WORDS_READ_WRITE
            : AIR_WORDS_READ);
      give_place(c, info, d->set, d->binding, is_storage ? SPVG_AIR_BUFFER : SPVG_AIR_CONSTANTS, n_buffers++,
            written[order[k]]);
      /* Metal 1.1's fragment functions only read */
      if (written[order[k]] && c->stage != 5)
         SPVG_REFUSE(c);
   }
   for (i = 0; i < c->n_vars && SPVG_OK(c); i++)
      if (id_of(c, c->vars[i].id)->sc == SPVG_SC_PUSH_CONSTANT)
      {
         c->vars[i].what = SPVG_V_CBUFFER;
         c->vars[i].handle = air_words(m, n_buffers, AIR_WORDS_CONSTANT);
         give_place(c, info, 0, 0, SPVG_AIR_PUSH, n_buffers++, 0);
      }

   /* the textures, then the samplers of those that have one */
   for (pass = 0; pass < 2; pass++)
      for (k = 0; k < n_bound && SPVG_OK(c); k++)
      {
         spvg_var *v = &c->vars[order[k]];
         const spvg_deco *d = &c->deco[v->id];
         const spvg_id *t = type_of(c, v->type);
         const unsigned dim = t->b & 0xffu, sampled = (t->b >> 8) & 0xffu, arrayed = t->b >> 16;
         if (id_of(c, v->id)->sc != SPVG_SC_UNIFORM_CONSTANT || v->shape == 10)
            continue;
         if (pass)
         {
            if (v->sampled)
            {
               v->sampler = air_sampler(m, n_samplers);
               give_place(c, info, d->set, d->binding, SPVG_AIR_SAMPLER, n_samplers++, 0);
            }
            continue;
         }
         if ((t->tkind != SPVG_T_IMAGE && t->tkind != SPVG_T_SAMPLED_IMAGE) || dim != 1 || (sampled != 1 && sampled != 2)
               || (arrayed && sampled != 1) || (t->scalar != SPVG_C_FLOAT && t->scalar != SPVG_C_UINT)
               || (v->sampled && (t->tkind != SPVG_T_SAMPLED_IMAGE || arrayed || t->scalar != SPVG_C_FLOAT))
               || (sampled == 2 && c->stage != 5))
         {
            SPVG_REFUSE(c);
            break;
         }
         v->what = SPVG_V_IMAGE;
         v->shape = (uint8_t)(arrayed ? 7 : 2);
         v->is_float = t->scalar == SPVG_C_FLOAT;
         v->handle = arrayed ? air_texture_array(m, n_textures, !v->is_float)
            : sampled == 2 ? air_texture_written(m, n_textures, !v->is_float)
            : air_texture(m, n_textures, 0, !v->is_float);
         give_place(c, info, d->set, d->binding, SPVG_AIR_TEXTURE, n_textures++, sampled == 2);
      }

   /* the first block: the inputs' scalars, the results' places */
   for (i = 0; i < c->n_vars && SPVG_OK(c); i++)
   {
      spvg_var *v = &c->vars[i];
      const spvg_id *t = type_of(c, v->type);
      if (v->what == SPVG_V_INPUT)
         for (k = 0; k < t->scalars; k++)
            c->pool[v->array_type + k] = t->scalars == 1 ? v->handle : air_extract(m, v->handle, k);
      else if (v->what == SPVG_V_LOCAL)
      {
         v->array_type = air_array_type(m, AIR_T_I32, t->scalars);
         v->handle = air_alloca(m, v->array_type);
      }
      else if (id_of(c, v->id)->sc == SPVG_SC_WORKGROUP)
      {
         /* memory the threadgroup shares: a word of it */
         if ((t->tkind != SPVG_T_INT && t->tkind != SPVG_T_BOOL) || t->scalars != 1)
            SPVG_REFUSE(c);
         v->what = SPVG_V_SHARED;
         v->handle = air_shared_word(m);
      }
      else if (v->what == SPVG_V_NONE)
         SPVG_REFUSE(c);
   }
   if (n_buffers > 31 || n_textures > 31 || n_samplers > 16)
      SPVG_REFUSE(c);
}

/* ---- memory ---- */

/* a pointer's place, @more words or scalars on */
static air_ref place(spvg_ctx *c, const spvg_ptr *p, uint32_t more)
{
   air_module *m = SPVG_MODULE(c);
   const air_ref fixed = air_i32(m, (int32_t)(p->offset + more));
   if (!p->has_dynamic)
      return fixed;
   if (p->offset + more == 0)
      return p->dynamic;
   return air_binop(m, AIR_ADD, p->dynamic, fixed);
}

/* an i32 of memory as a scalar of class @cls, and back */
static air_ref from_bits(spvg_ctx *c, air_ref bits, unsigned cls)
{
   air_module *m = SPVG_MODULE(c);
   if (cls == SPVG_C_FLOAT)
      return air_cast(m, AIR_BITCAST, bits, AIR_T_F1);
   if (cls == SPVG_C_BOOL)
      return air_cmp(m, AIR_ICMP_NE, bits, air_i32(m, 0));
   return bits;
}

static air_ref to_bits(spvg_ctx *c, air_ref v, unsigned cls)
{
   air_module *m = SPVG_MODULE(c);
   if (cls == SPVG_C_FLOAT)
      return air_cast(m, AIR_BITCAST, v, AIR_T_I32);
   if (cls == SPVG_C_BOOL)
      return air_cast(m, AIR_ZEXT, v, AIR_T_I32);
   return v;
}

/* where scalar @k of what @p points to is in memory; its class in @cls */
static air_ref word_at(spvg_ctx *c, const spvg_ptr *p, unsigned k, unsigned *cls)
{
   air_module *m = SPVG_MODULE(c);
   const spvg_var *v = &c->vars[p->var];
   uint32_t bytes = 0;
   *cls = scalar_at(c, p->type, k, &bytes);
   switch (v->what)
   {
      case SPVG_V_RAW_BUFFER: case SPVG_V_CBUFFER:
         if (bytes & 3u)
            SPVG_REFUSE(c);
         return air_word(m, v->handle, place(c, p, bytes / 4));
      case SPVG_V_LOCAL:
         return air_element(m, v->handle, place(c, p, k));
      case SPVG_V_SHARED:
         return v->handle;
      default: break;
   }
   SPVG_REFUSE(c);
   return v->handle;
}

static void load(spvg_ctx *c, const spvg_ptr *p, unsigned count, uint32_t out)
{
   air_module *m = SPVG_MODULE(c);
   const spvg_var *v = &c->vars[p->var];
   unsigned k;
   for (k = 0; k < count && SPVG_OK(c); k++)
   {
      unsigned cls;
      air_ref at;
      if (v->what == SPVG_V_INPUT)
      {
         if (p->has_dynamic)
            SPVG_REFUSE(c);
         else
            c->pool[out + k] = c->pool[v->array_type + p->offset + k];
         continue;
      }
      at = word_at(c, p, k, &cls);
      if (SPVG_OK(c))
         c->pool[out + k] = from_bits(c, air_load(m, at, 4), cls);
   }
}

static void store(spvg_ctx *c, const spvg_ptr *p, uint32_t value_id)
{
   air_module *m = SPVG_MODULE(c);
   const unsigned count = type_of(c, p->type)->scalars;
   unsigned k;
   if (c->vars[p->var].what == SPVG_V_CBUFFER)
      SPVG_REFUSE(c);
   for (k = 0; k < count && SPVG_OK(c); k++)
   {
      unsigned cls;
      const air_ref at = word_at(c, p, k, &cls);
      if (SPVG_OK(c))
         air_store(m, at, to_bits(c, val(c, value_id, k), cls), 4);
   }
}

/* Where the function returns: what the output variables hold. A fragment
 * that was discarded (@gone) has nothing to give. */
static void give_results(spvg_ctx *c, int gone)
{
   air_module *m = SPVG_MODULE(c);
   air_ref results[SPVG_MAX_VARS];
   unsigned i, k;
   for (i = 0; i < c->n_vars && SPVG_OK(c); i++)
   {
      const spvg_var *v = &c->vars[i];
      const unsigned n = v->output == SPVG_OUT_POSITION ? 4 : v->output ? type_of(c, v->type)->scalars : 0;
      const int is_float = v->is_float || v->output == SPVG_OUT_POSITION;
      const unsigned type = is_float ? AIR_T_F1 + n - 1 : AIR_T_I4;
      air_ref x[4];
      if (!n || v->element >= SPVG_MAX_VARS)
         continue;
      if (gone)
      {
         results[v->element] = air_zero(m, type);
         continue;
      }
      for (k = 0; k < n; k++)
      {
         x[k] = air_load(m, air_element(m, v->handle, air_i32(m, (int32_t)k)), 4);
         if (is_float)
            x[k] = air_cast(m, AIR_BITCAST, x[k], AIR_T_F1);
      }
      if (v->output == SPVG_OUT_POSITION)
         x[1] = air_binop(m, AIR_SUB, air_f32(m, 0x80000000u), x[1]);
      results[v->element] = vector_of(c, type, n, x);
   }
   air_ret(m, results);
}

/* OpAccessChain: each index a step into the type, and into the place */
static void access_chain(spvg_ctx *c, const uint32_t *w, unsigned count)
{
   air_module *m = SPVG_MODULE(c);
   spvg_ptr whole, p;
   spvg_id *e = id_of(c, w[2]);
   unsigned i, in_buffer;
   p = *ptr_of(c, w[3], &whole);
   in_buffer = c->vars[p.var].what == SPVG_V_RAW_BUFFER || c->vars[p.var].what == SPVG_V_CBUFFER;
   for (i = 4; i < count && SPVG_OK(c); i++)
   {
      const spvg_id *t = type_of(c, p.type);
      const spvg_id *index = id_of(c, w[i]);
      uint32_t unit;
      if (t->tkind == SPVG_T_STRUCT)
      {
         const uint32_t member = const_of(c, w[i]);
         unsigned k;
         if (member >= t->n || (in_buffer && (c->members[t->b + member].offset & 3u)))
         {
            SPVG_REFUSE(c);
            return;
         }
         if (in_buffer)
            p.offset += c->members[t->b + member].offset / 4;
         else
            for (k = 0; k < member; k++)
               p.offset += type_of(c, c->members[t->b + k].type)->scalars;
         p.type = c->members[t->b + member].type;
         continue;
      }
      if (t->tkind == SPVG_T_VECTOR)
         unit = 1;
      else if (t->tkind == SPVG_T_ARRAY || t->tkind == SPVG_T_RUNTIME_ARRAY)
         unit = !in_buffer ? type_of(c, t->a)->scalars : (t->b & 3u) ? 0 : t->b / 4;
      else
         unit = 0;
      if (!unit)
      {
         SPVG_REFUSE(c);
         return;
      }
      if (index->kind == SPVG_K_CONST)
         p.offset += c->pool[index->a] * unit;
      else
      {
         air_ref by = val(c, w[i], 0);
         if (unit != 1)
            by = air_binop(m, AIR_MUL, by, air_i32(m, (int32_t)unit));
         p.dynamic = p.has_dynamic ? air_binop(m, AIR_ADD, p.dynamic, by) : by;
         p.has_dynamic = 1;
      }
      p.type = t->a;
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

/* the high word of an unsigned product, in 16-bit halves: older GPUs of
 * Metal's have no 64-bit integers */
static air_ref mul_high_unsigned(spvg_ctx *c, air_ref a, air_ref b)
{
   air_module *m = SPVG_MODULE(c);
   const air_ref mask = air_i32(m, 0xffff), sixteen = air_i32(m, 16);
   const air_ref al = air_binop(m, AIR_AND, a, mask), ah = air_binop(m, AIR_LSHR, a, sixteen);
   const air_ref bl = air_binop(m, AIR_AND, b, mask), bh = air_binop(m, AIR_LSHR, b, sixteen);
   const air_ref t = air_binop(m, AIR_MUL, al, bl);
   const air_ref w1 = air_binop(m, AIR_ADD, air_binop(m, AIR_MUL, ah, bl), air_binop(m, AIR_LSHR, t, sixteen));
   const air_ref w2 = air_binop(m, AIR_ADD, air_binop(m, AIR_MUL, al, bh), air_binop(m, AIR_AND, w1, mask));
   return air_binop(m, AIR_ADD, air_binop(m, AIR_ADD, air_binop(m, AIR_MUL, ah, bh), air_binop(m, AIR_LSHR, w1, sixteen)),
         air_binop(m, AIR_LSHR, w2, sixteen));
}

/* the one of @a and @b that @predicate holds for against the other */
static air_ref pick(spvg_ctx *c, unsigned predicate, air_ref a, air_ref b)
{
   air_module *m = SPVG_MODULE(c);
   return air_select(m, air_cmp(m, predicate, a, b), a, b);
}

static air_ref call2(spvg_ctx *c, unsigned fn, air_ref a, air_ref b)
{
   air_ref args[2];
   args[0] = a;
   args[1] = b;
   return air_call(SPVG_MODULE(c), fn, args, 2);
}

static air_ref shift(spvg_ctx *c, unsigned op, air_ref a, uint32_t by, unsigned k)
{
   air_module *m = SPVG_MODULE(c);
   uint32_t bits;
   if (constant_operand(c, by, k, &bits))
      return (bits & 31u) ? air_binop(m, op, a, air_i32(m, (int32_t)(bits & 31u))) : a;
   return air_binop(m, op, a, air_binop(m, AIR_AND, operand(c, by, k), air_i32(m, 31)));
}

/* BitFieldSExtract, BitFieldUExtract: @width bits of @a from @offset on */
static air_ref bit_field(spvg_ctx *c, int is_signed, air_ref a, uint32_t offset, uint32_t width, unsigned k)
{
   air_module *m = SPVG_MODULE(c);
   const unsigned down = is_signed ? AIR_ASHR : AIR_LSHR;
   const air_ref low = air_i32(m, 31);
   uint32_t o = 0, n = 0;
   air_ref over, up, r;
   if (constant_operand(c, offset, k, &o) & constant_operand(c, width, k, &n))
   {
      /* (past the value's end it is undefined, as where the constants leave
       * the branch it is in out) */
      if (!n || n > 32 || o > 32 - n)
         return air_i32(m, 0);
      r = o + n < 32 ? air_binop(m, AIR_SHL, a, air_i32(m, (int32_t)(32 - n - o))) : a;
      return n < 32 ? air_binop(m, down, r, air_i32(m, (int32_t)(32 - n))) : r;
   }
   over = air_binop(m, AIR_SUB, air_i32(m, 32), operand(c, width, k));
   up = air_binop(m, AIR_SUB, over, operand(c, offset, k));
   r = air_binop(m, AIR_SHL, a, air_binop(m, AIR_AND, up, low));
   r = air_binop(m, down, r, air_binop(m, AIR_AND, over, low));
   return air_select(m, air_cmp(m, AIR_ICMP_EQ, operand(c, width, k), air_i32(m, 0)), air_i32(m, 0), r);
}

static void ext_inst(spvg_ctx *c, const uint32_t *w, unsigned count)
{
   air_module *m = SPVG_MODULE(c);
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
      const air_ref a = operand(c, w[5], k);
      air_ref r;
      switch (w[4])
      {
         case 4: r = air_call(m, AIR_FN_FABS, &a, 1); break;
         case 50: /* Fma: not fused, as "a * b + c" is not required to be */
            r = air_binop(m, AIR_ADD, air_binop(m, AIR_MUL, a, operand(c, w[6], k)), operand(c, w[7], k));
            break;
         case 5: /* SAbs */
            r = air_select(m, air_cmp(m, AIR_ICMP_SLT, a, air_i32(m, 0)), air_binop(m, AIR_SUB, air_i32(m, 0), a), a);
            break;
         case 37: r = call2(c, AIR_FN_FMIN, a, operand(c, w[6], k)); break;
         case 40: r = call2(c, AIR_FN_FMAX, a, operand(c, w[6], k)); break;
         case 43: /* FClamp */
            r = call2(c, AIR_FN_FMIN, call2(c, AIR_FN_FMAX, a, operand(c, w[6], k)), operand(c, w[7], k));
            break;
         case 38: r = pick(c, AIR_ICMP_ULT, a, operand(c, w[6], k)); break;
         case 39: r = pick(c, AIR_ICMP_SLT, a, operand(c, w[6], k)); break;
         case 41: r = pick(c, AIR_ICMP_UGT, a, operand(c, w[6], k)); break;
         case 42: r = pick(c, AIR_ICMP_SGT, a, operand(c, w[6], k)); break;
         case 44: /* UClamp */
            r = pick(c, AIR_ICMP_ULT, pick(c, AIR_ICMP_UGT, a, operand(c, w[6], k)), operand(c, w[7], k));
            break;
         case 45: /* SClamp */
            r = pick(c, AIR_ICMP_SLT, pick(c, AIR_ICMP_SGT, a, operand(c, w[6], k)), operand(c, w[7], k));
            break;
         case 73: /* FindILsb: -1 where there is none */
            r = air_select(m, air_cmp(m, AIR_ICMP_EQ, a, air_i32(m, 0)), air_i32(m, -1),
                  call2(c, AIR_FN_CTZ, a, air_i1(m, 0)));
            break;
         case 74: case 75: /* FindSMsb, FindUMsb: -1 where there is none, as of no bit set 32 are clear */
         {
            const air_ref x = w[4] == 75 ? a : air_binop(m, AIR_XOR, a, air_binop(m, AIR_ASHR, a, air_i32(m, 31)));
            r = air_binop(m, AIR_SUB, air_i32(m, 31), call2(c, AIR_FN_CLZ, x, air_i1(m, 0)));
            break;
         }
         default:
            SPVG_REFUSE(c);
            return;
      }
      c->pool[out + k] = r;
   }
}

/* ---- images ---- */

static const spvg_var *image_of(spvg_ctx *c, uint32_t id)
{
   const spvg_id *e = id_of(c, id);
   if (e->kind != SPVG_K_IMAGE)
   {
      SPVG_REFUSE(c);
      return &c->vars[0];
   }
   return &c->vars[e->a];
}

/* a texel buffer's texel @at, taken out of its words */
static void texel(spvg_ctx *c, const spvg_var *v, const spvg_air_texel *texels, unsigned n_texels, air_ref at,
      unsigned n, uint32_t out)
{
   air_module *m = SPVG_MODULE(c);
   const spvg_deco *d = &c->deco[v->id];
   const spvg_air_texel *f = NULL;
   unsigned i, k, each, shift_log2;
   for (i = 0; i < n_texels; i++)
      if (texels[i].set == d->set && texels[i].binding == d->binding)
         f = &texels[i];
   if (!f || (f->bits != 8 && f->bits != 16 && f->bits != 32) || !f->components || f->components > 4)
   {
      SPVG_REFUSE(c);
      return;
   }
   each = 32u / f->bits;                 /* components in a word */
   shift_log2 = each == 4 ? 2 : each == 2 ? 1 : 0;
   for (k = 0; k < n; k++)
   {
      air_ref word, down, x;
      if (k >= f->components)
      {
         c->pool[out + k] = air_i32(m, k == 3);
         continue;
      }
      if (f->components % each == 0)
      {
         const unsigned words = f->components / each;
         word = words > 1 ? air_binop(m, AIR_MUL, at, air_i32(m, (int32_t)words)) : at;
         if (k / each)
            word = air_binop(m, AIR_ADD, word, air_i32(m, (int32_t)(k / each)));
         down = air_i32(m, (int32_t)(k % each * f->bits));
      }
      else
      {
         air_ref part = f->components > 1 ? air_binop(m, AIR_MUL, at, air_i32(m, f->components)) : at;
         if (k)
            part = air_binop(m, AIR_ADD, part, air_i32(m, (int32_t)k));
         word = air_binop(m, AIR_LSHR, part, air_i32(m, (int32_t)shift_log2));
         down = air_binop(m, AIR_SHL, air_binop(m, AIR_AND, part, air_i32(m, (int32_t)each - 1)),
               air_i32(m, f->bits == 8 ? 3 : 4));
      }
      x = air_load(m, air_word(m, v->handle, word), 4);
      if (f->bits != 32)
      {
         x = air_binop(m, AIR_LSHR, x, down);
         if (f->is_signed)
         {
            const air_ref over = air_i32(m, 32 - f->bits);
            x = air_binop(m, AIR_ASHR, air_binop(m, AIR_SHL, x, over), over);
         }
         else
            x = air_binop(m, AIR_AND, x, air_i32(m, (int32_t)((1u << f->bits) - 1)));
      }
      c->pool[out + k] = x;
   }
}

static air_ref coordinates(spvg_ctx *c, uint32_t id, unsigned type)
{
   air_ref x[2];
   x[0] = val(c, id, 0);
   x[1] = val(c, id, 1);
   return vector_of(c, type, 2, x);
}

static void image_fetch(spvg_ctx *c, const uint32_t *w, unsigned count, const spvg_air_texel *texels, unsigned n_texels)
{
   air_module *m = SPVG_MODULE(c);
   const spvg_var *v = image_of(c, w[3]);
   const uint32_t out = result(c, w[1], w[2]);
   const unsigned n = type_of(c, w[1])->scalars;
   /* image operands: a level, then a constant offset */
   const unsigned mask = count >= 6 ? w[5] : 0;
   const unsigned offset_at = (mask & 2) ? 7 : 6;
   air_ref args[4], x[2], got;
   unsigned k = 0;
   if (!SPVG_OK(c))
      return;
   if (v->shape == 10)
   {
      texel(c, v, texels, n_texels, val(c, w[4], 0), n, out);
      return;
   }
   if ((mask & ~10u) || (mask && count < 6 + ((mask & 2) ? 1u : 0u) + ((mask & 8) ? 1u : 0u)))
   {
      SPVG_REFUSE(c);
      return;
   }
   x[0] = val(c, w[4], 0);
   x[1] = val(c, w[4], 1);
   if (mask & 8)
   {
      x[0] = air_binop(m, AIR_ADD, x[0], val(c, w[offset_at], 0));
      x[1] = air_binop(m, AIR_ADD, x[1], val(c, w[offset_at], 1));
   }
   args[k++] = v->handle;
   args[k++] = vector_of(c, AIR_T_I2, 2, x);
   if (v->shape == 7)
      args[k++] = val(c, w[4], 2);
   args[k++] = (mask & 2) ? val(c, w[6], 0) : air_i32(m, 0);
   got = air_call(m, v->shape == 7 ? (v->is_float ? AIR_FN_READ_ARRAY : AIR_FN_READ_ARRAY_UINT)
         : v->is_float ? AIR_FN_READ : AIR_FN_READ_UINT, args, k);
   for (k = 0; k < n; k++)
      c->pool[out + k] = air_extract(m, got, k);
}

static void image_sample(spvg_ctx *c, const uint32_t *w, unsigned count)
{
   air_module *m = SPVG_MODULE(c);
   const spvg_var *v = image_of(c, w[3]);
   const uint32_t out = result(c, w[1], w[2]);
   const unsigned n = type_of(c, w[1])->scalars;
   air_ref args[7], got;
   unsigned k;
   if (!SPVG_OK(c) || !v->sampled || count != 7 || w[5] != 2) /* a level alone */
   {
      SPVG_REFUSE(c);
      return;
   }
   args[0] = v->handle;
   args[1] = v->sampler;
   args[2] = coordinates(c, w[4], AIR_T_F2);
   args[3] = air_i1(m, 1);         /* (Apple's compiler has never written another) */
   args[4] = air_zero(m, AIR_T_I2);
   args[5] = air_i1(m, 1);
   args[6] = val(c, w[6], 0);
   got = air_call(m, AIR_FN_SAMPLE, args, 7);
   for (k = 0; k < n; k++)
      c->pool[out + k] = air_extract(m, got, k);
}

static void image_write(spvg_ctx *c, const uint32_t *w, unsigned count)
{
   air_module *m = SPVG_MODULE(c);
   const spvg_var *v = image_of(c, w[1]);
   air_ref args[4], x[4];
   unsigned k;
   if (!SPVG_OK(c) || v->shape != 2 || count != 4 || type_of(c, id_of(c, w[3])->type)->scalars != 4)
   {
      SPVG_REFUSE(c);
      return;
   }
   for (k = 0; k < 4; k++)
      x[k] = val(c, w[3], k);
   args[0] = v->handle;
   args[1] = coordinates(c, w[2], AIR_T_I2);
   args[2] = vector_of(c, v->is_float ? AIR_T_F4 : AIR_T_I4, 4, x);
   args[3] = air_i32(m, 0);
   air_call(m, v->is_float ? AIR_FN_WRITE : AIR_FN_WRITE_UINT, args, 4);
}

/* ---- the function ---- */

/* OpControlBarrier, OpMemoryBarrier. Metal has only the first until 3.2,
 * and every thread of the group has to come by it: the second is that one
 * where the group is one thread, and otherwise left out (spvg_air.h). */
static void barrier(spvg_ctx *c, unsigned op, const uint32_t *w)
{
   const uint32_t semantics = const_of(c, w[op == 224 ? 3 : 2]);
   const int memory = ((semantics & 0x40u) ? AIR_MEM_DEVICE : 0) | ((semantics & 0x100u) ? AIR_MEM_SHARED : 0)
      | ((semantics & 0x800u) ? AIR_MEM_TEXTURE : 0);
   const int alone = c->local_size[0] == 1 && c->local_size[1] == 1 && c->local_size[2] == 1;
   if (c->stage != 5 || (op == 224 && const_of(c, w[1]) != 2))
      SPVG_REFUSE(c);
   else if (op == 224 || (memory && alone))
      air_barrier(SPVG_MODULE(c), memory);
}

static void atomic(spvg_ctx *c, unsigned op, const uint32_t *w)
{
   air_module *m = SPVG_MODULE(c);
   spvg_ptr whole;
   const spvg_ptr *p = ptr_of(c, w[3], &whole);
   const uint32_t out = result(c, w[1], w[2]);
   const unsigned which = op == 234 ? 0 : op == 240 ? 1 : op == 241 ? 2 : op == 242 ? 3 : 4;
   const unsigned what = SPVG_OK(c) ? c->vars[p->var].what : 0;
   unsigned cls;
   if (what == SPVG_V_RAW_BUFFER)
      c->pool[out] = air_atomic(m, AIR_FN_ATOMIC_ADD + which, word_at(c, p, 0, &cls), val(c, w[6], 0));
   else if (what == SPVG_V_SHARED)
      c->pool[out] = air_atomic(m, AIR_FN_SHARED_ADD + which, c->vars[p->var].handle, val(c, w[6], 0));
   else
      SPVG_REFUSE(c);
}

/* a composite's scalar its indices name, and the type there */
static unsigned first_of(spvg_ctx *c, uint32_t *type, const uint32_t *w, unsigned at, unsigned count)
{
   unsigned first = 0;
   for (; at < count && SPVG_OK(c); at++)
   {
      const spvg_id *t = type_of(c, *type);
      unsigned j;
      if (t->tkind == SPVG_T_VECTOR || t->tkind == SPVG_T_ARRAY)
      {
         first += w[at] * (t->tkind == SPVG_T_VECTOR ? 1 : type_of(c, t->a)->scalars);
         *type = t->a;
      }
      else if (t->tkind == SPVG_T_STRUCT && w[at] < t->n)
      {
         for (j = 0; j < w[at]; j++)
            first += type_of(c, c->members[t->b + j].type)->scalars;
         *type = c->members[t->b + w[at]].type;
      }
      else
         SPVG_REFUSE(c);
   }
   return first;
}

static void phi(spvg_ctx *c, const uint32_t *w, unsigned count, unsigned word)
{
   /* one for each scalar, its values named once all exist */
   const unsigned n = type_of(c, w[1])->scalars;
   const uint32_t out = result(c, w[1], w[2]);
   const uint32_t lists = pool_take(c, n);
   unsigned k;
   if (!SPVG_OK(c) || c->n_phis >= SPVG_MAX_PHIS)
   {
      SPVG_REFUSE(c);
      return;
   }
   for (k = 0; k < n; k++)
      c->pool[out + k] = air_phi_list(SPVG_MODULE(c), air_type_of(scalar_at(c, w[1], k, NULL)), (count - 3) / 2,
            &c->pool[lists + k]);
   c->phis[c->n_phis].word = word;
   c->phis[c->n_phis++].first = lists;
}

static void local_variable(spvg_ctx *c, const uint32_t *w, unsigned count)
{
   air_module *m = SPVG_MODULE(c);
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
   v->array_type = air_array_type(m, AIR_T_I32, type_of(c, v->type)->scalars);
   v->handle = air_alloca(m, v->array_type);
   e->kind = SPVG_K_VAR;
   e->type = w[1];
   e->sc = SPVG_SC_FUNCTION;
   e->a = c->n_vars++;
}

/* what makes a value of its operands, scalar by scalar */
static void arithmetic(spvg_ctx *c, const uint32_t *w, unsigned op, unsigned count)
{
   air_module *m = SPVG_MODULE(c);
   const unsigned n = type_of(c, w[1])->scalars;
   const uint32_t out = result(c, w[1], w[2]);
   unsigned k;
   for (k = 0; k < n && SPVG_OK(c); k++)
   {
      const unsigned cls = scalar_at(c, w[1], k, NULL);
      const air_ref a = count > 3 ? operand(c, w[3], k) : 0;
      const air_ref b = count > 4 ? operand(c, w[4], k) : 0;
      air_ref r;
      switch (op)
      {
         case 124: /* Bitcast: between integers the same bits */
         {
            const unsigned from = scalar_at(c, id_of(c, w[3])->type, k, NULL);
            r = (from == SPVG_C_FLOAT) == (cls == SPVG_C_FLOAT) ? a : air_cast(m, AIR_BITCAST, a, air_type_of(cls));
            break;
         }
         case 110: r = air_convert(m, AIR_FN_S32_OF_F32, a); break;
         case 109: r = air_convert(m, AIR_FN_U32_OF_F32, a); break;
         case 111: r = air_convert(m, AIR_FN_F32_OF_S32, a); break;
         case 112: r = air_convert(m, AIR_FN_F32_OF_U32, a); break;
         case 126: r = air_binop(m, AIR_SUB, air_i32(m, 0), a); break;
         /* (LLVM numbers its operators on floats as those on integers) */
         case 128: case 129: r = air_binop(m, AIR_ADD, a, b); break;
         case 130: case 131: r = air_binop(m, AIR_SUB, a, b); break;
         case 132: case 133: case 142: r = air_binop(m, AIR_MUL, a, b); break;
         case 134: r = air_binop(m, AIR_UDIV, a, b); break;
         case 135: case 136: r = air_binop(m, AIR_SDIV, a, b); break;
         case 137: r = air_binop(m, AIR_UREM, a, b); break;
         case 138: r = air_binop(m, AIR_SREM, a, b); break;
         case 127: r = air_binop(m, AIR_SUB, air_f32(m, 0x80000000u), a); break;
         case 209: /* OpFwidth: |ddx| + |ddy| */
         {
            air_ref along[2];
            along[0] = air_call(m, AIR_FN_DFDX, &a, 1);
            along[1] = air_call(m, AIR_FN_DFDY, &a, 1);
            along[0] = air_call(m, AIR_FN_FABS, &along[0], 1);
            along[1] = air_call(m, AIR_FN_FABS, &along[1], 1);
            r = air_binop(m, AIR_ADD, along[0], along[1]);
            break;
         }
         case 180: case 181: case 182: case 183: case 184: case 185: case 186: case 187: case 188: case 189:
         case 190: case 191:
         {
            /* FOrdEqual to FUnordGreaterThanEqual, as LLVM's fcmp numbers them */
            static const uint8_t predicate[12] = { 1, 9, 6, 14, 4, 12, 2, 10, 5, 13, 3, 11 };
            r = air_cmp(m, predicate[op - 180], a, b);
            break;
         }
         case 164: case 170: r = air_cmp(m, AIR_ICMP_EQ, a, b); break;
         case 165: case 171: r = air_cmp(m, AIR_ICMP_NE, a, b); break;
         case 166: case 197: r = air_binop(m, AIR_OR, a, b); break;
         case 167: case 199: r = air_binop(m, AIR_AND, a, b); break;
         case 198: r = air_binop(m, AIR_XOR, a, b); break;
         case 168: r = air_binop(m, AIR_XOR, a, air_i1(m, 1)); break;
         case 200: r = air_binop(m, AIR_XOR, a, air_i32(m, -1)); break;
         case 169: r = air_select(m, a, b, operand(c, w[5], k)); break;
         case 172: r = air_cmp(m, AIR_ICMP_UGT, a, b); break;
         case 173: r = air_cmp(m, AIR_ICMP_SGT, a, b); break;
         case 174: r = air_cmp(m, AIR_ICMP_UGE, a, b); break;
         case 175: r = air_cmp(m, AIR_ICMP_SGE, a, b); break;
         case 176: r = air_cmp(m, AIR_ICMP_ULT, a, b); break;
         case 177: r = air_cmp(m, AIR_ICMP_SLT, a, b); break;
         case 178: r = air_cmp(m, AIR_ICMP_ULE, a, b); break;
         case 179: r = air_cmp(m, AIR_ICMP_SLE, a, b); break;
         case 194: r = shift(c, AIR_LSHR, a, w[4], k); break;
         case 195: r = shift(c, AIR_ASHR, a, w[4], k); break;
         case 196: r = shift(c, AIR_SHL, a, w[4], k); break;
         case 202: r = bit_field(c, 1, a, w[4], w[5], k); break;
         case 203: r = bit_field(c, 0, a, w[4], w[5], k); break;
         case 205: r = air_call(m, AIR_FN_POPCOUNT, &a, 1); break;
         default:
            SPVG_REFUSE(c);
            return;
      }
      c->pool[out + k] = r;
   }
}

/* what makes one of its operands' scalars as they are, or all of them
 * together; 0 for any other */
static int composite(spvg_ctx *c, const uint32_t *w, unsigned op, unsigned count)
{
   air_module *m = SPVG_MODULE(c);
   const unsigned n = type_of(c, w[1])->scalars;
   uint32_t out;
   unsigned k, i;
   switch (op)
   {
      case 1: /* Undef */
         out = result(c, w[1], w[2]);
         for (k = 0; k < n; k++)
            c->pool[out + k] = air_undef(m, air_type_of(scalar_at(c, w[1], k, NULL)));
         return 1;
      case 80: /* CompositeConstruct */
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
         return 1;
      case 81: /* CompositeExtract */
      {
         uint32_t type = id_of(c, w[3])->type;
         const unsigned first = first_of(c, &type, w, 4, count);
         out = result(c, w[1], w[2]);
         for (k = 0; k < n && SPVG_OK(c); k++)
            c->pool[out + k] = val(c, w[3], first + k);
         return 1;
      }
      case 82: /* CompositeInsert */
      {
         uint32_t type = id_of(c, w[4])->type;
         const unsigned first = first_of(c, &type, w, 5, count), part = SPVG_OK(c) ? type_of(c, type)->scalars : 0;
         out = result(c, w[1], w[2]);
         for (k = 0; k < n && SPVG_OK(c); k++)
            c->pool[out + k] = k >= first && k < first + part ? val(c, w[3], k - first) : val(c, w[4], k);
         return 1;
      }
      case 79: /* VectorShuffle */
      {
         const unsigned left = type_of(c, id_of(c, w[3])->type)->scalars;
         out = result(c, w[1], w[2]);
         for (k = 0; k < n && SPVG_OK(c); k++)
            c->pool[out + k] = w[5 + k] == 0xffffffffu ? air_undef(m, air_type_of(type_of(c, w[1])->scalar))
               : w[5 + k] < left ? val(c, w[3], w[5 + k]) : val(c, w[4], w[5 + k] - left);
         return 1;
      }
      case 149: /* IAddCarry: the sums, then the carries */
         out = result(c, w[1], w[2]);
         for (k = 0; k < n / 2 && SPVG_OK(c); k++)
         {
            const air_ref a = operand(c, w[3], k), sum = air_binop(m, AIR_ADD, a, operand(c, w[4], k));
            c->pool[out + k] = sum;
            c->pool[out + n / 2 + k] = air_cast(m, AIR_ZEXT, air_cmp(m, AIR_ICMP_ULT, sum, a), AIR_T_I32);
         }
         return 1;
      case 151: case 152: /* UMulExtended, SMulExtended: the low words, then the high */
         out = result(c, w[1], w[2]);
         for (k = 0; k < n / 2 && SPVG_OK(c); k++)
         {
            const air_ref a = operand(c, w[3], k), b = operand(c, w[4], k);
            air_ref high = mul_high_unsigned(c, a, b);
            if (op == 152)
            {
               /* signed from unsigned: less b where a is negative, less a where b is */
               const air_ref zero = air_i32(m, 0);
               high = air_binop(m, AIR_SUB, high, air_select(m, air_cmp(m, AIR_ICMP_SLT, a, zero), b, zero));
               high = air_binop(m, AIR_SUB, high, air_select(m, air_cmp(m, AIR_ICMP_SLT, b, zero), a, zero));
            }
            c->pool[out + k] = air_binop(m, AIR_MUL, a, b);
            c->pool[out + n / 2 + k] = high;
         }
         return 1;
      case 148: /* Dot */
      case 154: case 155: /* Any, All */
      {
         const unsigned from = type_of(c, id_of(c, w[3])->type)->scalars;
         air_ref r = 0;
         out = result(c, w[1], w[2]);
         for (k = 0; k < from && SPVG_OK(c); k++)
         {
            const air_ref x = op == 148 ? air_binop(m, AIR_MUL, val(c, w[3], k), val(c, w[4], k)) : val(c, w[3], k);
            r = !k ? x : air_binop(m, op == 148 ? AIR_ADD : op == 154 ? AIR_OR : AIR_AND, r, x);
         }
         if (SPVG_OK(c))
            c->pool[out] = r;
         return 1;
      }
      default: break;
   }
   return 0;
}

static void instruction(spvg_ctx *c, const uint32_t *w, unsigned op, unsigned count, unsigned word,
      const spvg_air_texel *texels, unsigned n_texels)
{
   air_module *m = SPVG_MODULE(c);
   spvg_ptr whole;
   uint32_t list;
   unsigned k;

   switch (op)
   {
      case 248: case 246: case 247: /* Label, LoopMerge, SelectionMerge */
      case 8: case 317: /* Line, NoLine */
         return;
      case 59: local_variable(c, w, count); return;
      case 65: case 66: access_chain(c, w, count); return;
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
         list = result(c, w[1], w[2]);
         load(c, ptr_of(c, w[3], &whole), type_of(c, w[1])->scalars, list);
         return;
      }
      case 62: store(c, ptr_of(c, w[1], &whole), w[2]); return;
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
      case 95: image_fetch(c, w, count, texels, n_texels); return;
      case 88: image_sample(c, w, count); return;
      case 99: image_write(c, w, count); return;
      case 229: case 234: case 240: case 241: case 242: atomic(c, op, w); return;
      case 224: case 225: barrier(c, op, w); return;
      case 245: phi(c, w, count, word); return;
      case 249: air_br(m, block_of(c, w[1])); return;
      case 250: air_br_if(m, val(c, w[1], 0), block_of(c, w[2]), block_of(c, w[3])); return;
      case 251: /* Switch */
         air_switch(m, val(c, w[1], 0), block_of(c, w[2]), (count - 3) / 2, &list);
         for (k = 3; k + 1 < count; k += 2)
            air_switch_case(m, list, (k - 3) / 2, (int32_t)w[k], block_of(c, w[k + 1]));
         return;
      case 252: /* Kill */
         if (c->stage != 4)
         {
            SPVG_REFUSE(c);
            return;
         }
         air_call(m, AIR_FN_DISCARD, NULL, 0);
         give_results(c, 1);
         return;
      case 253: give_results(c, 0); return;
      case 255: air_unreachable(m); return;
      case 12: ext_inst(c, w, count); return;
      default: break;
   }
   if (count < 3)
      SPVG_REFUSE(c);
   else if (!composite(c, w, op, count))
      arithmetic(c, w, op, count);
}

int spvg_air_from_spirv(void *scratch, const uint32_t *words, unsigned count, int system,
      const spvg_spec *specs, unsigned n_specs, const spvg_air_texel *texels, unsigned n_texels,
      spvg_air_info *info, air_blob *out)
{
   spvg_ctx *c = (spvg_ctx*)scratch;
   air_module *m = SPVG_MODULE(c);
   unsigned at, i;

   memset(info, 0, sizeof(*info));
   memset(c, 0, offsetof(spvg_ctx, ids));
   c->w = words;
   c->n = count;
   c->specs = specs;
   c->n_specs = n_specs;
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
   air_begin(m, (int)c->stage, system);
   if (c->group_size_id)
   {
      const spvg_id *e = id_of(c, c->group_size_id);
      if (e->kind != SPVG_K_CONST || type_of(c, e->type)->scalars != 3)
         SPVG_REFUSE(c);
      else
         memcpy(c->local_size, &c->pool[e->a], sizeof(c->local_size));
   }
   info->stage = c->stage;
   memcpy(info->local_size, c->local_size, sizeof(info->local_size));
   declare(c, info);

   for (at = c->code_begin; at < c->code_end && SPVG_OK(c); at += c->w[at] >> 16)
   {
      c->at_op = c->w[at] & 0xffffu;
      instruction(c, &c->w[at], c->at_op, c->w[at] >> 16, at, texels, n_texels);
   }
   /* each phi's values, now that every value exists */
   for (i = 0; i < c->n_phis && SPVG_OK(c); i++)
   {
      const uint32_t *w = &c->w[c->phis[i].word];
      const unsigned n = type_of(c, w[1])->scalars, pairs = ((w[0] >> 16) - 3) / 2;
      unsigned k, j;
      c->at_op = 245;
      for (j = 0; j < pairs; j++)
         for (k = 0; k < n && SPVG_OK(c); k++)
            air_phi_from(m, c->pool[c->phis[i].first + k], j, val(c, w[3 + 2 * j], k), block_of(c, w[4 + 2 * j]));
   }
   if (!SPVG_OK(c))
      return -1;
   if (air_finish(m, out))
   {
      SPVG_REFUSE(c);
      return -1;
   }
   return 0;
}
