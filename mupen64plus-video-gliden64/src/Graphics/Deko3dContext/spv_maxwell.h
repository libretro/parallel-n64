#ifndef SPV_MAXWELL_H
#define SPV_MAXWELL_H

/* The renderer's SPIR-V (vk_spirv.c) as Maxwell machine code for deko3d
 * (the Switch's Tegra X1, GM20B): no GLSL, no compiler, no precompiled
 * blobs. C89.
 *
 * What comes out is a DKSH, deko3d's shader module, in its two parts: the
 * control section, which dkShaderInitialize reads, and the code section,
 * which the GPU runs and so belongs in a DkMemBlockFlags_Code block. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MXW_NONE         0xffu
#define MXW_MAX_BINDINGS 16
#define MXW_CONTROL_SIZE 256u
/* both sections' alignment and granularity */
#define MXW_ALIGN        256u

/* SPIR-V set 0 binding n as deko3d's binding ids. A combined image
 * sampler keeps its number. */
typedef struct mxw_bindings
{
   uint8_t mxw_ubo[MXW_MAX_BINDINGS];    /* uniform block: its uniform buffer id */
   uint8_t mxw_image[MXW_MAX_BINDINGS];  /* storage image: its image id */
   uint8_t mxw_push_ubo;                 /* the push block's uniform buffer id */
} mxw_bindings;

/* a shader translated, in the scratch it was translated with */
typedef struct mxw_shader
{
   const uint8_t *mxw_control;       /* MXW_CONTROL_SIZE bytes */
   const uint8_t *mxw_code;
   uint32_t       mxw_code_size;     /* a multiple of MXW_ALIGN */
   uint32_t       mxw_warp_scratch;  /* bytes of scratch memory a warp needs */
   unsigned       mxw_gprs;
   unsigned       mxw_instructions;
   uint32_t       mxw_textures;      /* the texture ids it reads, a bit each */
   uint32_t       mxw_images;        /* and the image ids it reads or writes */
} mxw_shader;

size_t mxw_scratch_size(void);

/* 0 on success. @scratch: mxw_scratch_size() bytes, kept between calls;
 * what @out points at is there until the next call with it. */
int mxw_from_spirv(void *scratch, const uint32_t *spv, unsigned words,
      const mxw_bindings *b, mxw_shader *out);

/* For the tests: the line of spv_maxwell.c that refused the last shader
 * given @scratch, or minus the line of spv_parse.c; 0 for neither. */
int mxw_refused_at(const void *scratch);

#ifdef __cplusplus
}
#endif

#endif
