#ifndef SPV_DRAKO3D_H
#define SPV_DRAKO3D_H

/* SPIR-V as a shader module (DKSH) for drako3d, on the console: the Switch
 * 2's GPU, a T239, runs other code than the Switch's. The compiler is
 * uam2's runtime library, libuam2rt (github.com/ouncebrew/uam2). What it
 * asks of a module is made here: everything in descriptor set 0, each kind
 * of binding numbered by drako3d's slots, and a uniform block in the push
 * constants' place. C89. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum dk2_kind
{
   DK2_UNIFORM = 0,   /* a uniform block */
   DK2_STORAGE,       /* a storage block */
   DK2_TEXTURE,       /* a combined image sampler, or a texel buffer */
   DK2_IMAGE,         /* a storage image */
   DK2_PUSH           /* the push constants, a uniform buffer here */
};

/* The slot of a binding, among those of its kind */
typedef uint32_t (*dk2_slot_t)(const void *user, enum dk2_kind kind, uint32_t set, uint32_t binding);

typedef struct dk2_shader
{
   uint8_t *dk2_dksh;           /* dk2_free gives it back */
   const uint8_t *dk2_control;  /* what dkShaderInitialize reads */
   const uint8_t *dk2_code;     /* what the GPU runs, at a multiple of 256 */
   uint32_t dk2_control_size;
   uint32_t dk2_code_size;      /* a multiple of 256 */
   uint32_t dk2_warp_scratch;   /* bytes of scratch memory a warp needs */
   uint32_t dk2_textures;       /* the texture slots it has, a bit each */
   uint32_t dk2_images;         /* and the image slots */
} dk2_shader;

/* The words uam2 takes in @words' place, malloc'd; NULL for a module that is
 * malformed, or no memory */
uint32_t *dk2_rewrite(const uint32_t *words, size_t count, dk2_slot_t slot, const void *user,
      size_t *out_count, dk2_shader *out);

/* False, and why in @err, where there is no module. Any thread may call it,
 * and several at once. */
int dk2_from_spirv(const uint32_t *words, size_t count, dk2_slot_t slot, const void *user,
      dk2_shader *out, char *err, size_t err_size);

void dk2_free(dk2_shader *sh);

#ifdef __cplusplus
}
#endif

#endif
