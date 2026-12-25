#ifndef DK_KEPT_H
#define DK_KEPT_H

/* The combiners' own shaders as machine code kept from one session to the
 * next, by their SPIR-V: what a driver's pipeline cache is to the Vulkan
 * renderer, in its place in the files the plugins keep. One buffer, which is
 * what is handed back to be written: a header, then the shaders one after
 * the other. Of one console and one compiler; another's, or a damaged one,
 * is none. One thread at a time. C89. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Past this, only what the session asked for is handed back */
#define DKK_MOST (24u << 20)

typedef struct dkk_shader
{
   uint32_t dkk_key_hi, dkk_key_lo;
   uint32_t dkk_control_size;   /* its control section, which follows this */
   uint32_t dkk_code_size;      /* its code, after that */
   uint32_t dkk_scratch;        /* bytes of scratch memory a warp needs */
   uint32_t dkk_textures;       /* the texture ids it reads, a bit each */
   uint32_t dkk_images;         /* and the image ids */
   uint32_t dkk_used;           /* this session; 0 where it is written */
} dkk_shader;

typedef struct dkk_store
{
   uint64_t  dkk_version;
   uint8_t  *dkk_bytes;
   size_t    dkk_size, dkk_room;
   uint32_t *dkk_slots;         /* by key: where a shader is, in words; 0 for none */
   uint32_t  dkk_slot_count, dkk_count;
   int       dkk_changed;
} dkk_store;

/* What an earlier session handed back, copied (NULL, 0: none). @version:
 * of the compiler and the console. */
void dkk_open(dkk_store *s, uint64_t version, const void *kept, size_t size);
/* NULL for one that is not kept. Its sections follow it; there until the next
 * dkk_add. */
const dkk_shader *dkk_find(dkk_store *s, const uint32_t *words, unsigned count);
/* @about: all but the key. Without memory for it, it is not kept. */
void dkk_add(dkk_store *s, const uint32_t *words, unsigned count, const dkk_shader *about,
      const void *control, const void *code);
/* The store's end, with its buffer for the caller to write and free; NULL
 * for nothing kept. @changed: whether it is other than what was opened. */
void *dkk_take(dkk_store *s, size_t *size, int *changed);
void dkk_free(dkk_store *s);

#ifdef __cplusplus
}
#endif

#endif
