#ifndef DK_BAKED_H
#define DK_BAKED_H

/* The renderer's own shaders as machine code made ahead, a set for the
 * Switch (baked/switch1.inc) and one for the Switch 2 (baked/switch2.inc),
 * from tools/deko3d/bake_shaders.c. A shader is known by its SPIR-V. A
 * combiner's own is not among them: it is a game's. They are in groups, by
 * the settings that use them, each one Zstandard frame. C89. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKR_UBO_VALUES 0
#define DKR_UBO_PUSH   1

/* SPIR-V's bindings (vk_shaders.h) as the renderer gives them: to
 * spv_maxwell.c, and what spv_drako3d.c's dk2_slot_t returns. Textures keep
 * theirs. */
#define DKB_BINDINGS(b) do { \
   memset((b), MXW_NONE, sizeof(*(b))); \
   (b)->mxw_ubo[VKR_BIND_VALUES]     = DKR_UBO_VALUES; \
   (b)->mxw_push_ubo                 = DKR_UBO_PUSH; \
   (b)->mxw_image[VKR_BIND_DEPTH_Z]  = 0; \
   (b)->mxw_image[VKR_BIND_DEPTH_DZ] = 1; \
} while (0)
#define DKB_SLOT(kind, binding) ((kind) == DK2_PUSH ? DKR_UBO_PUSH : (kind) == DK2_UNIFORM ? DKR_UBO_VALUES \
   : (kind) == DK2_IMAGE ? ((binding) == VKR_BIND_DEPTH_Z ? 0u : 1u) : (binding))

typedef struct dkb_entry
{
   uint32_t dkb_key_hi, dkb_key_lo;
   uint32_t dkb_group;
   uint32_t dkb_offset;         /* in that: its control section, its code after it */
   uint32_t dkb_control_size;
   uint32_t dkb_code_size;
   uint32_t dkb_scratch;        /* bytes of scratch memory a warp needs */
   uint32_t dkb_textures;       /* the texture ids it reads, a bit each */
   uint32_t dkb_images;         /* and the image ids */
} dkb_entry;

typedef struct dkb_group
{
   uint32_t dkb_packed, dkb_packed_size;
   uint32_t dkb_size;
} dkb_group;

/* The shader made of @words, its control section in @control and its code
 * after that; NULL for one that is not among them, or
 * without the memory to unpack its group. From any thread. */
const dkb_entry *dkb_find(const uint32_t *words, unsigned count, const uint8_t **control);

/* What names the console and its compiler, for what else is kept of theirs:
 * the set changes with either */
uint64_t dkb_version(void);

/* Gives the unpacked groups back, with nobody asking for a shader */
void dkb_free(void);

#ifdef __cplusplus
}
#endif

#endif
