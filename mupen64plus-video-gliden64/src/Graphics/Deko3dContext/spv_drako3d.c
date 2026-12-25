/* SPIR-V as a shader module for drako3d (spv_drako3d.h). C89. */

#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <rthreads/rthreads.h>
#include <uam2rt.h>

#include "spv_drako3d.h"

/* uam2's compiler, Mesa's, goes deep: more than the 128 KB a thread of the
 * frontend's has on this console. */
#define DK2_STACK (1024u * 1024)

#define DK2_DKSH_MAGIC 0x48534b44u

enum
{
   DK2_OP_ENTRY_POINT       = 15,
   DK2_OP_FIRST_TYPE        = 19,   /* OpTypeVoid */
   DK2_OP_TYPE_IMAGE        = 25,
   DK2_OP_TYPE_SAMPLED      = 27,
   DK2_OP_TYPE_ARRAY        = 28,
   DK2_OP_TYPE_RUNTIME      = 29,
   DK2_OP_TYPE_STRUCT       = 30,
   DK2_OP_TYPE_POINTER      = 32,
   DK2_OP_CONSTANT_NULL     = 46,
   DK2_OP_FUNCTION          = 54,
   DK2_OP_VARIABLE          = 59,
   DK2_OP_DECORATE          = 71,
   DK2_OP_COPY_OBJECT       = 83,
   DK2_OP_IMAGE_QUERY_LOD   = 105,
   DK2_MODEL_FRAGMENT       = 4,
   DK2_DECO_BUFFER_BLOCK    = 3,
   DK2_DECO_BINDING         = 33,
   DK2_DECO_SET             = 34,
   DK2_CLASS_CONSTANT       = 0,
   DK2_CLASS_UNIFORM        = 2,
   DK2_CLASS_PUSH           = 9,
   DK2_CLASS_STORAGE        = 12
};

/* What is known of an id */
typedef struct dk2_id
{
   uint32_t dk2_at;             /* its instruction, 0 none of interest */
   uint32_t dk2_set, dk2_binding;
   uint8_t  dk2_buffer_block, dk2_bound;
} dk2_id;

/* Which kind of binding a variable is; false for none */
static int variable_kind(const uint32_t *w, const dk2_id *ids, uint32_t bound, uint32_t at, enum dk2_kind *kind)
{
   const uint32_t storage = w[at + 3];
   uint32_t type = w[at + 1], depth;
   if (storage == DK2_CLASS_PUSH)
   {
      *kind = DK2_PUSH;
      return 1;
   }
   if (storage == DK2_CLASS_STORAGE)
   {
      *kind = DK2_STORAGE;
      return 1;
   }
   if (storage != DK2_CLASS_UNIFORM && storage != DK2_CLASS_CONSTANT)
      return 0;
   /* through the pointer and what arrays there are */
   for (depth = 0; depth < 8; depth++)
   {
      uint32_t t, op;
      if (type >= bound || !(t = ids[type].dk2_at))
         return 0;
      op = w[t] & 0xffffu;
      if (op == DK2_OP_TYPE_POINTER)
         type = w[t + 3];
      else if (op == DK2_OP_TYPE_ARRAY || op == DK2_OP_TYPE_RUNTIME)
         type = w[t + 2];
      else if (op == DK2_OP_TYPE_STRUCT)
      {
         *kind = ids[type].dk2_buffer_block ? DK2_STORAGE : DK2_UNIFORM;
         return 1;
      }
      else if (op == DK2_OP_TYPE_SAMPLED)
      {
         *kind = DK2_TEXTURE;
         return 1;
      }
      else if (op == DK2_OP_TYPE_IMAGE)
      {
         /* (its Sampled operand: 2 is read and written without a sampler) */
         *kind = w[t + 7] == 2 ? DK2_IMAGE : DK2_TEXTURE;
         return 1;
      }
      else
         return 0;
   }
   return 0;
}

/* The words an instruction has at least, for what is read of it here */
static uint32_t least_words(uint32_t op)
{
   switch (op)
   {
      case DK2_OP_ENTRY_POINT:  return 4;
      case DK2_OP_TYPE_IMAGE:   return 9;
      case DK2_OP_TYPE_SAMPLED: return 3;
      case DK2_OP_TYPE_ARRAY:   return 4;
      case DK2_OP_TYPE_RUNTIME: return 3;
      case DK2_OP_TYPE_STRUCT:  return 2;
      case DK2_OP_TYPE_POINTER: return 4;
      case DK2_OP_VARIABLE:     return 4;
      case DK2_OP_DECORATE:     return 3;
      case DK2_OP_IMAGE_QUERY_LOD: return 5;
      default: break;
   }
   return 1;
}

uint32_t *dk2_rewrite(const uint32_t *words, size_t count, dk2_slot_t slot, const void *user,
      size_t *out_count, dk2_shader *out)
{
   uint32_t *to = NULL, bound, push = 0, model = DK2_MODEL_FRAGMENT, lod_type = 0;
   size_t at, n = 0;
   dk2_id *ids = NULL;
   int placed = 0, zero = 0;

   memset(out, 0, sizeof(*out));
   if (count < 5 || words[0] != 0x07230203u || words[3] > 0x400000u)
      return NULL;
   bound = words[3];
   ids   = (dk2_id*)calloc((size_t)bound + 1, sizeof(*ids));
   to    = (uint32_t*)malloc((count + 11) * sizeof(*to));
   if (!ids || !to)
      goto fail;
   for (at = 5; at < count; at += words[at] >> 16)
   {
      const uint32_t *w = words + at, len = w[0] >> 16, op = w[0] & 0xffffu;
      uint32_t id = 0;
      if (len < least_words(op) || len > count - at)
         goto fail;
      if (op == DK2_OP_DECORATE)
      {
         if (w[1] >= bound || ((w[2] == DK2_DECO_BINDING || w[2] == DK2_DECO_SET) && len < 4))
            goto fail;
         if (w[2] == DK2_DECO_BUFFER_BLOCK)
            ids[w[1]].dk2_buffer_block = 1;
         else if (w[2] == DK2_DECO_BINDING)
         {
            ids[w[1]].dk2_binding = w[3];
            ids[w[1]].dk2_bound   = 1;
         }
         else if (w[2] == DK2_DECO_SET)
            ids[w[1]].dk2_set = w[3];
      }
      else if (op == DK2_OP_VARIABLE)
      {
         id = w[2];
         if (w[3] == DK2_CLASS_PUSH)
            push = id;
      }
      else if (op == DK2_OP_ENTRY_POINT)
         model = w[1];
      /* The level a sample would come from is a pixel stage's to ask, the
       * others have no neighbours. Mesa's answer there is a zero that is one
       * component short, which stops uam2 (nir_validate): a zero of both. */
      else if (op == DK2_OP_IMAGE_QUERY_LOD && model != DK2_MODEL_FRAGMENT && !lod_type)
         lod_type = w[1];
      else if (op == DK2_OP_TYPE_IMAGE || op == DK2_OP_TYPE_SAMPLED || op == DK2_OP_TYPE_ARRAY
            || op == DK2_OP_TYPE_RUNTIME || op == DK2_OP_TYPE_STRUCT || op == DK2_OP_TYPE_POINTER)
         id = w[1];
      if (id >= bound)
         goto fail;
      if (id)
         ids[id].dk2_at = (uint32_t)at;
   }

   memcpy(to, words, 5 * sizeof(*to));
   if (lod_type)
      to[3] = bound + 1;
   n = 5;
   for (at = 5; at < count; at += words[at] >> 16)
   {
      const uint32_t *w = words + at, len = w[0] >> 16, op = w[0] & 0xffffu;
      if (push && !placed && op >= DK2_OP_FIRST_TYPE && op <= DK2_OP_TYPE_POINTER)
      {
         /* (where the decorations end) */
         to[n++] = 4u << 16 | DK2_OP_DECORATE;
         to[n++] = push;
         to[n++] = DK2_DECO_SET;
         to[n++] = 0;
         to[n++] = 4u << 16 | DK2_OP_DECORATE;
         to[n++] = push;
         to[n++] = DK2_DECO_BINDING;
         to[n++] = slot(user, DK2_PUSH, 0, 0);
         placed  = 1;
      }
      if (lod_type && !zero && op == DK2_OP_FUNCTION)
      {
         to[n++] = 3u << 16 | DK2_OP_CONSTANT_NULL;
         to[n++] = lod_type;
         to[n++] = bound;
         zero    = 1;
      }
      if (lod_type && op == DK2_OP_IMAGE_QUERY_LOD)
      {
         to[n++] = 4u << 16 | DK2_OP_COPY_OBJECT;
         to[n++] = w[1];
         to[n++] = w[2];
         to[n++] = bound;
         continue;
      }
      memcpy(to + n, w, len * sizeof(*to));
      if (op == DK2_OP_DECORATE && w[2] == DK2_DECO_SET)
         to[n + 3] = 0;
      else if (op == DK2_OP_DECORATE && w[2] == DK2_DECO_BINDING)
      {
         const dk2_id *id = &ids[w[1]];
         enum dk2_kind kind;
         if (!id->dk2_at || (words[id->dk2_at] & 0xffffu) != DK2_OP_VARIABLE
               || !variable_kind(words, ids, bound, id->dk2_at, &kind))
            goto fail;
         to[n + 3] = slot(user, kind, id->dk2_set, id->dk2_binding);
         if (to[n + 3] < 32 && kind == DK2_TEXTURE)
            out->dk2_textures |= 1u << to[n + 3];
         else if (to[n + 3] < 32 && kind == DK2_IMAGE)
            out->dk2_images |= 1u << to[n + 3];
      }
      else if (op == DK2_OP_TYPE_POINTER && w[2] == DK2_CLASS_PUSH)
         to[n + 2] = DK2_CLASS_UNIFORM;
      else if (op == DK2_OP_VARIABLE && w[3] == DK2_CLASS_PUSH)
         to[n + 3] = DK2_CLASS_UNIFORM;
      n += len;
   }
   free(ids);
   *out_count = n;
   return to;

fail:
   free(ids);
   free(to);
   return NULL;
}

typedef struct dk2_job
{
   const uint32_t *words;
   size_t count;
   uint8_t *dksh;
   size_t size;
   char *log;
} dk2_job;

static void compile_thread(void *user)
{
   dk2_job *job = (dk2_job*)user;
   size_t at;
   for (at = 5; at < job->count; at += job->words[at] >> 16)
      if ((job->words[at] & 0xffffu) == DK2_OP_ENTRY_POINT)
         break;
   if (at >= job->count || !uam2rt_init())
      return;
   /* (Uam2rtStage's order is that of SPIR-V's execution models) */
   job->dksh = (uint8_t*)uam2rt_compile_spirv(job->words, job->count, (Uam2rtStage)job->words[at + 1],
         (const char*)(job->words + at + 3), NULL, 0, &job->size, &job->log);
   uam2rt_exit();
}

static uint32_t word_at(const uint8_t *p, size_t at)
{
   uint32_t v;
   memcpy(&v, p + at, 4);
   return v;
}

static void say(char *err, size_t size, const char *what)
{
   if (!size)
      return;
   strncpy(err, what, size - 1);
   err[size - 1] = '\0';
}

int dk2_from_spirv(const uint32_t *words, size_t count, dk2_slot_t slot, const void *user,
      dk2_shader *out, char *err, size_t err_size)
{
   dk2_job job;
   sthread_t *thread;
   uint32_t *to;

   memset(&job, 0, sizeof(job));
   if (!(to = dk2_rewrite(words, count, slot, user, &job.count, out)))
   {
      say(err, err_size, "malformed SPIR-V");
      return 0;
   }
   job.words = to;
   if (!(thread = sthread_create_with_stack_size(compile_thread, &job, DK2_STACK)))
   {
      free(to);
      say(err, err_size, "no thread to compile on");
      return 0;
   }
   sthread_join(thread);
   free(to);
   /* the header, then the program's: of one program, both parts whole */
   if (   !job.dksh || job.size < 88 || word_at(job.dksh, 0) != DK2_DKSH_MAGIC || word_at(job.dksh, 20) != 1
       || word_at(job.dksh, 16) > job.size - 64 || word_at(job.dksh, 8) > job.size
       || word_at(job.dksh, 12) != job.size - word_at(job.dksh, 8))
   {
      say(err, err_size, job.log && *job.log ? job.log : "uam2 made no module");
      free(job.log);
      free(job.dksh);
      return 0;
   }
   free(job.log);
   out->dk2_dksh         = job.dksh;
   out->dk2_control      = job.dksh;
   out->dk2_control_size = word_at(job.dksh, 8);
   out->dk2_code         = job.dksh + out->dk2_control_size;
   out->dk2_code_size    = word_at(job.dksh, 12);
   out->dk2_warp_scratch = word_at(job.dksh, word_at(job.dksh, 16) + 20);
   return 1;
}

void dk2_free(dk2_shader *sh)
{
   free(sh->dk2_dksh);
   memset(sh, 0, sizeof(*sh));
}
